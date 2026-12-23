# xpget - wget for Windows XP with modern HTTPS

A single static `xpget.exe` (~6 MB, no installer, no DLLs) that downloads over HTTP/HTTPS and runs on
Windows XP SP2/SP3 and everything newer.

* **TLS 1.2 and 1.3** with Go's own TLS stack (XP's SChannel only does TLS 1.0).
* **Built-in Mozilla CA bundle** (`cacert.pem`, embedded and checksum-verified), so sites using Let's Encrypt etc.
  verify correctly even though XP's certificate store is years out of date. `--system-certs` uses the Windows store instead.
* Redirects, resume (`-c`, also automatic on retry), progress bar with speed/ETA, `Content-Disposition` file names,
  extra headers (`-H`), proxies from `HTTP_PROXY`/`HTTPS_PROXY`, stall timeout, retries.
* Needs SSE2 (any Pentium 4 / Atom / Core). For older CPUs build with `GO386=softfloat`.

Build with a Windows-XP-capable Go toolchain (`go-legacy-winxp`, see `build.sh`); `xp_pe_check.py` then verifies that every
imported Windows function exists in XP SP3's DLLs.
