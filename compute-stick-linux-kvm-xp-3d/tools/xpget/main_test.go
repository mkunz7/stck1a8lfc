package main

import (
	"bytes"
	"crypto/sha256"
	"fmt"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
	"time"
)

var timeZero time.Time

func payload(n int) []byte {
	b := make([]byte, n)
	for i := range b {
		b[i] = byte(i*7 + i/251)
	}
	return b
}

func TestDownloadHTTPSNamesAndRedirects(t *testing.T) {
	data := payload(300000)
	mux := http.NewServeMux()
	mux.HandleFunc("/files/data.bin", func(w http.ResponseWriter, r *http.Request) { http.ServeContent(w, r, "data.bin", timeZero, bytes.NewReader(data)) })
	mux.HandleFunc("/go", func(w http.ResponseWriter, r *http.Request) { http.Redirect(w, r, "/files/data.bin", http.StatusFound) })
	mux.HandleFunc("/cd", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Disposition", `attachment; filename="../evil\name.txt"`)
		w.Write([]byte("hello"))
	})
	srv := httptest.NewTLSServer(mux)
	defer srv.Close()

	dir := t.TempDir()
	cwd, _ := os.Getwd()
	os.Chdir(dir)
	defer os.Chdir(cwd)

	var out, errb bytes.Buffer
	if rc := run([]string{"-q", "-k", srv.URL + "/go"}, &out, &errb); rc != 0 {
		t.Fatalf("rc=%d %s", rc, errb.String())
	}
	got, _ := os.ReadFile(filepath.Join(dir, "data.bin"))
	if sha256.Sum256(got) != sha256.Sum256(data) {
		t.Fatalf("content mismatch (%d bytes)", len(got))
	}
	if rc := run([]string{"-q", "-k", srv.URL + "/cd"}, &out, &errb); rc != 0 {
		t.Fatalf("rc=%d %s", rc, errb.String())
	}
	if b, err := os.ReadFile(filepath.Join(dir, "name.txt")); err != nil || string(b) != "hello" {
		t.Fatalf("Content-Disposition name not sanitised/used: %v %q", err, b)
	}
}

func TestUntrustedCertFailsWithoutK(t *testing.T) {
	srv := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { w.Write([]byte("x")) }))
	defer srv.Close()
	var out, errb bytes.Buffer
	if rc := run([]string{"-q", "-r", "0", "-o", "-", srv.URL}, &out, &errb); rc == 0 {
		t.Fatal("expected certificate failure")
	}
	if !strings.Contains(errb.String(), "certificate") {
		t.Fatalf("unexpected error text: %s", errb.String())
	}
}

func TestResume(t *testing.T) {
	data := payload(100000)
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		http.ServeContent(w, r, "r.bin", timeZero, bytes.NewReader(data))
	}))
	defer srv.Close()
	f := filepath.Join(t.TempDir(), "r.bin")
	os.WriteFile(f, data[:40000], 0o644)
	var out, errb bytes.Buffer
	if rc := run([]string{"-q", "-c", "-o", f, srv.URL + "/r.bin"}, &out, &errb); rc != 0 {
		t.Fatalf("rc=%d %s", rc, errb.String())
	}
	got, _ := os.ReadFile(f)
	if !bytes.Equal(got, data) {
		t.Fatalf("resume produced %d bytes, want %d", len(got), len(data))
	}
	// already complete -> 416 handled as success
	if rc := run([]string{"-q", "-c", "-o", f, srv.URL + "/r.bin"}, &out, &errb); rc != 0 {
		t.Fatalf("complete file: rc=%d %s", rc, errb.String())
	}
}

func TestStdoutAndHeaders(t *testing.T) {
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Length", strconv.Itoa(len(r.UserAgent())))
		fmt.Fprint(w, r.UserAgent())
	}))
	defer srv.Close()
	var out, errb bytes.Buffer
	if rc := run([]string{"-q", "-U", "ua-test", "-o", "-", srv.URL}, &out, &errb); rc != 0 || out.String() != "ua-test" {
		t.Fatalf("rc=%d out=%q err=%s", rc, out.String(), errb.String())
	}
}

func TestEmbeddedBundleLoads(t *testing.T) {
	if n := strings.Count(string(embeddedCAs), "BEGIN CERTIFICATE"); n < 100 {
		t.Fatalf("embedded CA bundle looks wrong (%d certs)", n)
	}
}
