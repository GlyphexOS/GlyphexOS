# QuickJS in GlyphexOS

Upstream: QuickJS 2026-06-04 by Fabrice Bellard and Charlie Gordon
(https://bellard.org/quickjs/), MIT license (LICENSE). Only the engine files
are vendored (no quickjs-libc, no qjs/qjsc).

Used by the Browser package (packages/browser/native/js*.c -> lib/web.so),
never by the kernel. Built with `-DGLYPHEX -include malloc.h
-Ipackages/browser/native/qjsport` (pthread stand-in: one runtime per task).

Local patch (one):

- `quickjs.c`, `getTimezoneOffset()`: a `GLYPHEX` branch that asks the
  system time zone (`gx_js_tz_offset_minutes`), because newlib's `struct tm`
  has no `tm_gmtoff`.
