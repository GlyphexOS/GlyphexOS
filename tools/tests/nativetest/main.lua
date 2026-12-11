-- QEMU self-test of the native loader: require a lib/*.so, call into it, use
-- a kernel export from it (gx_home through the library), then quit.
local t = require("nativetest")
gx.log("nativetest: add(2, 3) = " .. t.add(2, 3) .. ", strlen = " .. t.len("glyphex"))
