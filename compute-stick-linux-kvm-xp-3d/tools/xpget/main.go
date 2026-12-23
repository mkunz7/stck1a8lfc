// xpget - a small wget/curl -O style downloader for Windows XP (and everything newer).
//
// Built with a Windows-XP-capable Go toolchain (go-legacy-winxp) it speaks TLS 1.2 / TLS 1.3 with its own
// TLS stack and its own Mozilla CA bundle, so it works on XP where SChannel is stuck on TLS 1.0 and the
// Windows root store is years out of date (no ISRG Root X1 / Let's Encrypt, no modern cross-signs).
package main

import (
	"context"
	"crypto/tls"
	"crypto/x509"
	_ "embed"
	"errors"
	"fmt"
	"io"
	"mime"
	"net"
	"net/http"
	"net/url"
	"os"
	"path"
	"strconv"
	"strings"
	"time"
)

//go:embed cacert.pem
var embeddedCAs []byte

const version = "1.0"

type headerList []string

func (h *headerList) String() string     { return strings.Join(*h, "; ") }
func (h *headerList) Set(v string) error { *h = append(*h, v); return nil }

type options struct {
	output      string
	cont        bool
	quiet       bool
	timeout     time.Duration
	retries     int
	userAgent   string
	headers     headerList
	insecure    bool
	cacert      string
	systemCerts bool
	showHeaders bool
	maxRedirs   int
	tlsMin      uint16
}

func usage(w io.Writer) {
	fmt.Fprintf(w, `xpget %s - download files over HTTP/HTTPS (TLS 1.2/1.3, works on Windows XP)

usage: xpget [options] URL [URL...]

  -o FILE       save as FILE ("-" = standard output). Default: name from the server/URL
  -c            continue a partially downloaded file (HTTP Range)
  -q            quiet (no progress bar)
  -t SECONDS    give up when no data arrives for SECONDS (default 30)
  -r N          retries after a failure, resuming where possible (default 3)
  -U AGENT      User-Agent string (default "xpget/%s")
  -H "N: V"     extra request header (repeatable)
  -S            print the server response headers
  -k            do not verify the server certificate (insecure)
  --cacert PEM  trust the CAs in this PEM file instead of the built-in Mozilla bundle
  --system-certs  use the Windows certificate store instead of the built-in bundle
  --tls-min 1.0|1.1|1.2|1.3   lowest accepted TLS version (default 1.2)
  --max-redirs N              redirects to follow (default 10)
  -V            print version and exit
`, version, version)
}

// parseArgs is a tiny getopt that accepts both "-o file" and "--cacert file"/"--cacert=file".
func parseArgs(args []string) (*options, []string, error) {
	o := &options{timeout: 30 * time.Second, retries: 3, userAgent: "xpget/" + version, maxRedirs: 10, tlsMin: tls.VersionTLS12}
	var urls []string
	need := func(i *int, name string) (string, error) {
		if *i+1 >= len(args) {
			return "", fmt.Errorf("option %s needs a value", name)
		}
		*i++
		return args[*i], nil
	}
	for i := 0; i < len(args); i++ {
		a := args[i]
		val := ""
		if strings.HasPrefix(a, "--") && strings.Contains(a, "=") {
			p := strings.SplitN(a, "=", 2)
			a, val = p[0], p[1]
		}
		get := func() (string, error) {
			if val != "" {
				return val, nil
			}
			return need(&i, a)
		}
		var err error
		var v string
		switch a {
		case "-o", "-O", "--output":
			o.output, err = get()
		case "-c", "--continue":
			o.cont = true
		case "-q", "--quiet":
			o.quiet = true
		case "-t", "--timeout":
			if v, err = get(); err == nil {
				n, e := strconv.Atoi(v)
				if e != nil || n < 1 {
					return nil, nil, fmt.Errorf("bad timeout %q", v)
				}
				o.timeout = time.Duration(n) * time.Second
			}
		case "-r", "--retries":
			if v, err = get(); err == nil {
				n, e := strconv.Atoi(v)
				if e != nil || n < 0 {
					return nil, nil, fmt.Errorf("bad retry count %q", v)
				}
				o.retries = n
			}
		case "-U", "--user-agent":
			o.userAgent, err = get()
		case "-H", "--header":
			if v, err = get(); err == nil {
				o.headers = append(o.headers, v)
			}
		case "-S", "--server-response":
			o.showHeaders = true
		case "-k", "--insecure":
			o.insecure = true
		case "--cacert":
			o.cacert, err = get()
		case "--system-certs":
			o.systemCerts = true
		case "--max-redirs":
			if v, err = get(); err == nil {
				n, e := strconv.Atoi(v)
				if e != nil || n < 0 {
					return nil, nil, fmt.Errorf("bad redirect count %q", v)
				}
				o.maxRedirs = n
			}
		case "--tls-min":
			if v, err = get(); err == nil {
				switch v {
				case "1.0":
					o.tlsMin = tls.VersionTLS10
				case "1.1":
					o.tlsMin = tls.VersionTLS11
				case "1.2":
					o.tlsMin = tls.VersionTLS12
				case "1.3":
					o.tlsMin = tls.VersionTLS13
				default:
					return nil, nil, fmt.Errorf("bad TLS version %q", v)
				}
			}
		case "-V", "--version":
			fmt.Printf("xpget %s\n", version)
			os.Exit(0)
		case "-h", "-?", "--help":
			usage(os.Stdout)
			os.Exit(0)
		default:
			if strings.HasPrefix(a, "-") && a != "-" {
				return nil, nil, fmt.Errorf("unknown option %s (try -h)", a)
			}
			urls = append(urls, a)
		}
		if err != nil {
			return nil, nil, err
		}
	}
	if len(urls) == 0 {
		return nil, nil, errors.New("no URL given (try -h)")
	}
	if o.output != "" && len(urls) > 1 {
		return nil, nil, errors.New("-o can only be used with a single URL")
	}
	return o, urls, nil
}

func newClient(o *options) (*http.Client, error) {
	tlsCfg := &tls.Config{MinVersion: o.tlsMin, InsecureSkipVerify: o.insecure}
	switch {
	case o.insecure:
	case o.systemCerts:
		// RootCAs == nil -> the platform verifier (CryptoAPI on Windows)
	case o.cacert != "":
		pemData, err := os.ReadFile(o.cacert)
		if err != nil {
			return nil, err
		}
		pool := x509.NewCertPool()
		if !pool.AppendCertsFromPEM(pemData) {
			return nil, fmt.Errorf("no certificates found in %s", o.cacert)
		}
		tlsCfg.RootCAs = pool
	default:
		pool := x509.NewCertPool()
		pool.AppendCertsFromPEM(embeddedCAs)
		tlsCfg.RootCAs = pool
	}
	tr := &http.Transport{
		Proxy:                 http.ProxyFromEnvironment,
		DialContext:           (&net.Dialer{Timeout: 20 * time.Second, KeepAlive: 30 * time.Second}).DialContext,
		TLSClientConfig:       tlsCfg,
		TLSHandshakeTimeout:   20 * time.Second,
		ResponseHeaderTimeout: o.timeout,
		DisableCompression:    true, // we want the real bytes (progress, resume, checksums)
		ForceAttemptHTTP2:     true,
		MaxIdleConns:          2,
	}
	return &http.Client{
		Transport: tr,
		CheckRedirect: func(req *http.Request, via []*http.Request) error {
			if len(via) > o.maxRedirs {
				return fmt.Errorf("stopped after %d redirects", o.maxRedirs)
			}
			return nil
		},
	}, nil
}

func fileNameFor(rawURL string, resp *http.Response) string {
	if cd := resp.Header.Get("Content-Disposition"); cd != "" {
		if _, params, err := mime.ParseMediaType(cd); err == nil && params["filename"] != "" {
			if n := safeBase(params["filename"]); n != "" {
				return n
			}
		}
	}
	// after redirects the final URL is usually the most informative
	for _, u := range []*url.URL{resp.Request.URL} {
		if n := safeBase(path.Base(u.Path)); n != "" && n != "/" {
			return n
		}
	}
	if u, err := url.Parse(rawURL); err == nil {
		if n := safeBase(path.Base(u.Path)); n != "" && n != "/" {
			return n
		}
	}
	return "index.html"
}

func safeBase(n string) string {
	n = strings.NewReplacer("\\", "/", ":", "_", "*", "_", "?", "_", "\"", "_", "<", "_", ">", "_", "|", "_").Replace(n)
	n = path.Base(n)
	if n == "." || n == ".." || n == "/" {
		return ""
	}
	if un, err := url.PathUnescape(n); err == nil {
		n = strings.NewReplacer("/", "_", "\\", "_").Replace(un)
	}
	return n
}

func human(n int64) string {
	f := float64(n)
	for _, u := range []string{"B", "KB", "MB", "GB"} {
		if f < 1024 || u == "GB" {
			if u == "B" {
				return fmt.Sprintf("%d B", n)
			}
			return fmt.Sprintf("%.1f %s", f, u)
		}
		f /= 1024
	}
	return ""
}

type progress struct {
	w       io.Writer
	name    string
	total   int64
	base    int64
	done    int64
	start   time.Time
	last    time.Time
	enabled bool
}

func (p *progress) add(n int) {
	p.done += int64(n)
	if !p.enabled || time.Since(p.last) < 250*time.Millisecond {
		return
	}
	p.last = time.Now()
	p.draw()
}

func (p *progress) draw() {
	cur := p.base + p.done
	el := time.Since(p.start).Seconds()
	rate := 0.0
	if el > 0 {
		rate = float64(p.done) / el
	}
	nm := p.name
	if len(nm) > 28 {
		nm = nm[:25] + "..."
	}
	if p.total > 0 {
		pct := float64(cur) * 100 / float64(p.total)
		eta := "--:--"
		if rate > 0 {
			s := int(float64(p.total-cur) / rate)
			eta = fmt.Sprintf("%02d:%02d", s/60, s%60)
		}
		fmt.Fprintf(p.w, "\r%-28s %5.1f%% %9s / %-9s %9s/s ETA %s  ", nm, pct, human(cur), human(p.total), human(int64(rate)), eta)
	} else {
		fmt.Fprintf(p.w, "\r%-28s %9s  %9s/s  ", nm, human(cur), human(int64(rate)))
	}
}

// stallReader cancels the request when no data arrives for the timeout.
type stallReader struct {
	r      io.Reader
	timer  *time.Timer
	d      time.Duration
	cancel context.CancelFunc
	prog   *progress
}

func (s *stallReader) Read(b []byte) (int, error) {
	n, err := s.r.Read(b)
	if n > 0 {
		s.timer.Reset(s.d)
		s.prog.add(n)
	}
	return n, err
}

func hint(err error) string {
	var inv x509.CertificateInvalidError
	var unk x509.UnknownAuthorityError
	var host x509.HostnameError
	switch {
	case errors.As(err, &inv) && (inv.Reason == x509.Expired):
		return "hint: the certificate is expired or not yet valid - check the date/time of this PC (a dead CMOS battery is common on old machines), or use -k"
	case errors.As(err, &unk):
		return "hint: the server certificate is not signed by a CA in the built-in Mozilla bundle (corporate proxy? self-signed?) - use --cacert file.pem or -k"
	case errors.As(err, &host):
		return "hint: the certificate is for a different host name than the URL"
	}
	return ""
}

// download fetches one URL; returns (final file name, error). It resumes automatically when retrying.
func download(o *options, client *http.Client, rawURL string, stdout, stderr io.Writer) (string, error) {
	name := o.output
	var written int64
	var lastErr error
	for attempt := 0; attempt <= o.retries; attempt++ {
		if attempt > 0 {
			fmt.Fprintf(stderr, "\nretry %d/%d after error: %v\n", attempt, o.retries, lastErr)
			time.Sleep(time.Duration(attempt) * 2 * time.Second)
		}
		ctx, cancel := context.WithCancel(context.Background())
		req, err := http.NewRequestWithContext(ctx, "GET", rawURL, nil)
		if err != nil {
			cancel()
			return name, err
		}
		req.Header.Set("User-Agent", o.userAgent)
		req.Header.Set("Accept", "*/*")
		for _, h := range o.headers {
			if i := strings.Index(h, ":"); i > 0 {
				req.Header.Set(strings.TrimSpace(h[:i]), strings.TrimSpace(h[i+1:]))
			}
		}
		var offset int64
		if name != "" && name != "-" && (o.cont || attempt > 0) {
			if st, e := os.Stat(name); e == nil && st.Size() > 0 {
				offset = st.Size()
				req.Header.Set("Range", fmt.Sprintf("bytes=%d-", offset))
			}
		}
		resp, err := client.Do(req)
		if err != nil {
			cancel()
			lastErr = err
			if h := hint(err); h != "" {
				return name, fmt.Errorf("%v\n%s", err, h)
			}
			continue
		}
		if o.showHeaders {
			fmt.Fprintf(stderr, "  %s\n", resp.Status)
			for k, v := range resp.Header {
				fmt.Fprintf(stderr, "  %s: %s\n", k, strings.Join(v, ", "))
			}
		}
		if name == "" {
			name = fileNameFor(rawURL, resp)
		}
		switch {
		case resp.StatusCode == http.StatusRequestedRangeNotSatisfiable && offset > 0:
			resp.Body.Close()
			cancel()
			return name, nil // already complete
		case resp.StatusCode == http.StatusPartialContent:
		case resp.StatusCode == http.StatusOK:
			offset = 0 // server ignored Range (or fresh download)
		default:
			resp.Body.Close()
			cancel()
			e := fmt.Errorf("server returned %s", resp.Status)
			if resp.StatusCode >= 500 || resp.StatusCode == 429 {
				lastErr = e
				continue
			}
			return name, e
		}

		var out io.Writer
		var f *os.File
		if name == "-" {
			out = stdout
		} else {
			flag := os.O_CREATE | os.O_WRONLY | os.O_TRUNC
			if offset > 0 {
				flag = os.O_WRONLY | os.O_APPEND
			}
			f, err = os.OpenFile(name, flag, 0o644)
			if err != nil {
				resp.Body.Close()
				cancel()
				return name, err
			}
			out = f
		}
		total := int64(-1)
		if resp.ContentLength >= 0 {
			total = resp.ContentLength + offset
		}
		prog := &progress{w: stderr, name: name, total: total, base: offset, start: time.Now(), enabled: !o.quiet && name != "-"}
		sr := &stallReader{r: resp.Body, d: o.timeout, cancel: cancel, prog: prog}
		sr.timer = time.AfterFunc(o.timeout, cancel)
		n, copyErr := io.Copy(out, sr)
		sr.timer.Stop()
		resp.Body.Close()
		cancel()
		written += n
		if f != nil {
			if cerr := f.Close(); copyErr == nil {
				copyErr = cerr
			}
		}
		if prog.enabled {
			prog.draw()
			fmt.Fprintln(stderr)
		}
		if copyErr == nil && (total < 0 || offset+n == total) {
			return name, nil
		}
		if copyErr == nil {
			copyErr = fmt.Errorf("connection closed early (%d of %d bytes)", offset+n, total)
		}
		lastErr = copyErr
	}
	return name, lastErr
}

func run(args []string, stdout, stderr io.Writer) int {
	o, urls, err := parseArgs(args)
	if err != nil {
		fmt.Fprintf(stderr, "xpget: %v\n", err)
		return 2
	}
	client, err := newClient(o)
	if err != nil {
		fmt.Fprintf(stderr, "xpget: %v\n", err)
		return 1
	}
	rc := 0
	for _, u := range urls {
		if !strings.Contains(u, "://") {
			u = "https://" + u
		}
		if !o.quiet {
			fmt.Fprintf(stderr, "--> %s\n", u)
		}
		name, err := download(o, client, u, stdout, stderr)
		if err != nil {
			fmt.Fprintf(stderr, "xpget: %s: %v\n", u, err)
			rc = 1
			continue
		}
		if !o.quiet && name != "-" {
			if st, e := os.Stat(name); e == nil {
				fmt.Fprintf(stderr, "saved %s (%s)\n", name, human(st.Size()))
			}
		}
	}
	return rc
}

func main() {
	os.Exit(run(os.Args[1:], os.Stdout, os.Stderr))
}
