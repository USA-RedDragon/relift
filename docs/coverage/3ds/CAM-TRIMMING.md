# Nintendo 3DS camera trimming IPC

`cam:u` stores trimming configuration, independently for the two camera ports.
This implementation does not open a camera, activate capture, transfer images,
or start the camera driver. Unsupported commands stop at their named service
boundary. Configuration IPC can be exercised without a camera source.

| Command | Request header | Success reply header |
| --- | --- | --- |
| [SetTrimming](https://3dbrew.org/wiki/CAMU:SetTrimming) | `0x000E0080` | `0x000E0040` |
| [IsTrimming](https://3dbrew.org/wiki/CAMU:IsTrimming) | `0x000F0040` | `0x000F0080` |
| [SetTrimmingParams](https://3dbrew.org/wiki/CAMU:SetTrimmingParams) | `0x00100140` | `0x00100040` |
| [GetTrimmingParams](https://3dbrew.org/wiki/CAMU:GetTrimmingParams) | `0x00110040` | `0x00110140` |
| [SetTrimmingParamsCenter](https://3dbrew.org/wiki/CAMU:SetTrimmingParamsCenter) | `0x00120140` | `0x00120040` |

[libctru](https://github.com/devkitPro/libctru/blob/b6a148795aa173d5708ddf8352bc6411c1671fad/libctru/source/services/cam.c)
uses a port mask for setters and reads the low 16 bits of each returned
coordinate. [Azahar's CAM implementation](https://github.com/azahar-emu/azahar/blob/303e667317e0835d6725b4bbde7d26685005edc0/src/core/hle/service/cam/cam.cpp)
is the behavioral reference for the empty-mask no-op, single-port queries, zero
initial configuration, and invalid selector result `0xE0E053ED`. It also supplies
the centering rule: halve the difference between camera and trim dimensions,
then add the trim dimensions to obtain the end coordinates. 3dbrew documents
signed center dimensions, but Azahar reads them as unsigned. Negative dimensions
therefore stop by name rather than silently choosing one interpretation.
