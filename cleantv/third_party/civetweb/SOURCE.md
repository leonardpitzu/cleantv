CivetWeb 1.16, pinned to upstream tag `v1.16` (release commit `d7ba35b`).
Source: https://github.com/civetweb/civetweb/tree/v1.16

The embedded server source is kept in `src/` with its public header in
`civetweb.h`. This build enables IPv6 and disables TLS, CGI, WebSocket, zlib,
Lua and Duktape features that cleanTV does not use. It is built as a static
library for the daemon. The upstream license and credits are retained beside
the source; `LICENSE.md` is copied to runtime packages.

Only `civetweb.c` and the `.inl` files it includes in this configuration are
kept. Not kept from upstream `src/`: `src/third_party/` (Lua, Duktape and
SQLite), `main.c`, `CivetServer.cpp`, `CMakeLists.txt`, and the modules the
disabled features include: `mod_lua.inl`, `mod_lua_shared.inl`,
`civetweb_private_lua.h`, `mod_duktape.inl`, `mod_mbedtls.inl`,
`mod_zlib.inl`, `openssl_dl.inl`, `wolfssl_extras.inl` and `http2.inl`.
