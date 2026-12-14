# Third-party notices

cleanTV is MIT licensed ([LICENSE](LICENSE)). It includes, links to or was
built from the components below. Each keeps its own licence; the text sits at
the path given, or is the licence named by its SPDX id at the address given.

## Source and data kept in this repository

| Component | Used for | Licence | Licence text |
| :-------- | :------- | :------ | :----------- |
| [Glasshouse](https://github.com/rorygallagher2024/glasshouse) (Rory Gallagher, and its contributors) | The LG and partner host names in the blocker's lists (`cleantv/src/service/adblock.cpp`) that its own lists have and the older ones lacked | MIT | The copyright notice in [LICENSE](LICENSE) |
| [CivetWeb](https://github.com/civetweb/civetweb) 1.16 | The daemon's HTTP server, built in | MIT | [cleantv/third_party/civetweb/LICENSE.md](cleantv/third_party/civetweb/LICENSE.md); credits in `CREDITS.md` beside it; copied into runtime packages as `LICENSE-civetweb.txt` |
| [StevenBlack/hosts](https://github.com/StevenBlack/hosts) | The advertising and measurement host entries of the on-TV blocker, reviewed against it | MIT | [cleantv/third_party/adblock-domains/SOURCE.md](cleantv/third_party/adblock-domains/SOURCE.md) |
| [Life's Good Without Spying](https://github.com/lewisdoesstuff/lifesgoodwithoutspying) (Lewis Wood) | The host names of LG's SmartAd, screen recognition, performance reporting, Home, ThinQ and LG Channels services in the on-TV blocker's lists, taken by way of Glasshouse, which classified them | MIT | [cleantv/third_party/adblock-domains/LICENSE-lifesgoodwithoutspying.txt](cleantv/third_party/adblock-domains/LICENSE-lifesgoodwithoutspying.txt); where they came from is in [SOURCE.md](cleantv/third_party/adblock-domains/SOURCE.md) beside it |

## Linked from the webOSbrew SDK

The TV builds link these from the [webOSbrew native toolchain](https://github.com/webosbrew/native-toolchain)
and ship the notice with the runtime package (`cleantv/tools/runtime_payload.py`;
the sources of the notices are in [cleantv/third_party/sdk-runtime-notices/SOURCE.md](cleantv/third_party/sdk-runtime-notices/SOURCE.md)).

| Component | Used for | Licence |
| :-------- | :------- | :------ |
| [json-c](https://github.com/json-c/json-c) 0.16, linked statically | JSON | MIT; the notice is [cleantv/assets/LICENSE-json-c.txt](cleantv/assets/LICENSE-json-c.txt) |
| [curl](https://curl.se/) 7.87.0 (`libcurl.so.4`) | MQTT over TLS | curl ([COPYING](https://raw.githubusercontent.com/curl/curl/curl-7_87_0/COPYING)) |
| [OpenSSL](https://www.openssl.org/) 1.1.1q | TLS for libcurl | OpenSSL and SSLeay ([LICENSE](https://raw.githubusercontent.com/openssl/openssl/OpenSSL_1_1_1q/LICENSE)) |
| GCC runtime (`libatomic`) 12.2.0 | Atomic operations on the TV's ARM CPU | GPL-3.0-or-later with the GCC Runtime Library Exception ([COPYING.RUNTIME](https://raw.githubusercontent.com/gcc-mirror/gcc/releases/gcc-12.2.0/COPYING.RUNTIME)) |

## Used from the build machine, not shipped

MkDocs, Material for MkDocs and the other tools in `.github/workflows/` build
the documentation and run the checks only.

## Trademarks

LG and webOS are trademarks of LG Electronics. cleanTV is not affiliated with
LG.

The projects the code descends from are credited in [NOTICE](NOTICE).
