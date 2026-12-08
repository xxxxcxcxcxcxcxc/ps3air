# shairplay

This vendored subset is based on [juhovh/shairplay at 096b61a](https://github.com/juhovh/shairplay/commit/096b61ad14c90169f438e690d096e3fcf87e504e). The upstream license map is in [LICENSE](LICENSE) and the applicable LGPL terms are in [COPYING.LGPL-2.1](COPYING.LGPL-2.1). Per-file notices cover the MIT-licensed ALAC and HTTP parser code and the BSD-licensed axTLS crypto code.

The port retains the RTSP parser, legacy AirPort RSA and AES-CBC operations, RTP packet reordering and ALAC decoding. It uses IPv4 UDP, limits connections and network allocations, and outputs native-endian 16-bit stereo PCM. The PS3 build uses the SDK's libnet and PPU thread interfaces.
