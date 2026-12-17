# Third-party software

DispV itself is under the MIT licence (`LICENSE`). These parts have their own licences.

| Part | Licence | Where | Source |
|---|---|---|---|
| Qt 6 | LGPL 3.0 | DLLs in the Windows zip; system packages on Ubuntu | https://download.qt.io/archive/qt/ (Windows: 6.10.2) |
| FFmpeg | LGPL 3.0 (Windows zip); Ubuntu's own build on Ubuntu | DLLs in the Windows zip; system packages on Ubuntu | https://github.com/FFmpeg/FFmpeg (branch `release/8.1`), built by https://github.com/BtbN/FFmpeg-Builds |
| Monocypher | BSD-2-Clause or CC0-1.0 | `third_party/monocypher`, compiled in | https://monocypher.org |
| Virtual Display Driver 24.12.24 | MIT | `packaging/windows/driver`, unmodified | https://github.com/VirtualDrivers/Virtual-Display-Driver |
| GCC runtime libraries | GPL 3.0 with the GCC Runtime Library Exception | DLLs in the Windows zip | https://gcc.gnu.org |
| winpthreads (MinGW-w64) | MIT and BSD-3-Clause | DLL in the Windows zip | https://www.mingw-w64.org |

Qt and FFmpeg are unmodified and dynamically linked: on Windows you can replace their DLLs, next
to `DispV.exe`, with your own compatible builds. The licence texts are in the `licenses` folder of
the Windows zip, and in `packaging/licenses` and `third_party` in the source code.
