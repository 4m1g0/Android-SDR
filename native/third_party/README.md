# Vendored libraries

| Library | Version | Commit | Licence |
|---|---|---|---|
| [libusb](https://github.com/libusb/libusb) | 1.0.29 | 15a7ebb4d426c5ce196684347d2b7cafad862626 | LGPL-2.1-or-later |
| [librtlsdr](https://github.com/osmocom/rtl-sdr) | 2.0.3 | 797f8143266d983c56d8f35d2d442527529dd8a5 | GPL-2.0-or-later |
| [libhackrf](https://github.com/greatscottgadgets/hackrf) | 2026.01.3 | tag v2026.01.3 | BSD-3-Clause |
| [rtl_433](https://github.com/merbanan/rtl_433) | 25.12 | ea7d504877df751a202432d47dbb0c425ab0a93c | GPL-2.0-or-later |
| [mbelib](https://github.com/szechyjs/mbelib) | 1.3.0 | copied from web-sdr | ISC |

The frame format of LR-FHSS (`native/core/lora_fhss_code.cpp`: polynomials, interleavers, hop sequences) is the one of Semtech's radio-independent encoder, `lr_fhss_mac.c` of
[sx126x_driver](https://github.com/Lora-net/sx126x_driver) (Clear BSD, `LICENSE.semtech-lr-fhss`), through web-sdr; the receiver is our own.

mbelib (DMR voice) is unmodified; AMBE+2 may be covered by patents in some countries. libusb is unmodified (only the files Android needs were copied). librtlsdr has one change, marked `LIZARD-SDR`:
`rtlsdr_open_fd()`, which opens the dongle from the file descriptor given by Android's `UsbDeviceConnection`, because an app cannot
enumerate USB devices by itself. libhackrf has the same change (`hackrf_open_fd()`) and smaller USB transfers.
rtl_433 has only the files needed for decoding and two one-line casts, also marked (fineoffset_wh43.c, fineoffset_wh46.c); `native/ism/rtl433_compat.h` redirects its
exit, fprintf and gettimeofday.
