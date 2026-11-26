# Third-party notices

DocxReader's original source, tests and build scripts use GPL-3.0-or-later. The complete GPLv3 text is in [LICENSE](LICENSE). The components below retain their own copyright notices and terms.

| Component | Files and use | Terms and source |
| --- | --- | --- |
| Notepad++ plugin template | `third_party/npp/PluginInterface.h`, plugin ABI | The header grants GPLv3 or later. [Template revision abd8c239](https://github.com/npp-plugins/plugintemplate/tree/abd8c2394936e934753db08ab1684aae1dcf7fd4) |
| Notepad++ 8.9.9.1 | `Notepad_plus_msgs.h`, `menuCmdID.h`, host messages and command IDs | Both headers grant GPLv3 or later. The distribution includes the project's GPLv3 license file. [Terms](third_party/npp/LICENSE) · [Source](https://github.com/notepad-plus-plus/notepad-plus-plus/tree/v8.9.9.1) |
| Scintilla | `Scintilla.h` and `Sci_Position.h` from the same Notepad++ revision | Neil Hodgson's permissive Scintilla license. Headers are used at build time. The editor implementation comes with the host. [Terms](third_party/npp/Scintilla-License.txt) |
| miniz 3.1.2 | `third_party/miniz/`. ZIP and inflate code compiled into the DLL. `miniz_export.h` is a local static-build shim. | MIT, with a public-domain dedication also present in the upstream source. The ZIP reader carries the additional credit reproduced below. [Terms](third_party/miniz/LICENSE) · [Source](https://github.com/richgel999/miniz/tree/3.1.2) |
| libc++, libc++abi, libunwind | C++ runtime components from Zig 0.15.2 | Apache-2.0 WITH LLVM-exception. The supplied notices also retain historical terms. [libc++](third_party/toolchain/libcxx.txt) · [libc++abi](third_party/toolchain/libcxxabi.txt) · [libunwind](third_party/toolchain/libunwind.txt) |
| MinGW-w64 and winpthreads | Windows headers and static runtime support supplied by Zig | MinGW-w64 uses ZPL-2.1 with file-specific exceptions. The bundled winpthreads notice uses MIT terms. [MinGW-w64](third_party/toolchain/MinGW-w64.txt) · [winpthreads](third_party/toolchain/Winpthreads.txt) |
| MinGW-w64 Control Flow Guard support | `third_party/toolchain/cfguard/guard_dispatch.S` and `loadcfg.S`, assembled into the x64 DLL | Both files carry a public-domain dedication and warranty disclaimer. [Dispatcher](https://github.com/mingw-w64/mingw-w64/blob/v13.0.0/mingw-w64-crt/cfguard/guard_dispatch.S) · [Load configuration](https://github.com/mingw-w64/mingw-w64/blob/master/mingw-w64-crt/crt/loadcfg.S) |
| Zig 0.15.2 | Build tool and distribution of the target library sources | Zig's own code uses MIT terms. LLVM and target libraries have their respective licenses above. [Zig license](third_party/toolchain/Zig.txt) · [Toolchain sources](https://github.com/ziglang/zig/tree/0.15.2/lib) |

Windows supplies the imported system DLLs, including XmlLite. Notepad++, Microsoft Word, Windows libraries and the compiler are distributed separately from this plugin. Test documents for the public suite are generated from the project’s own fixture recipes.

## miniz ZIP reader

The following notice accompanies `miniz_zip.c`. Keep it with redistributions of the plugin.

> Copyright 2013-2014 RAD Game Tools and Valve Software
> Copyright 2010-2014 Rich Geldreich and Tenacious Software LLC
> Copyright 2016 Martin Raiber
> All Rights Reserved.
>
> Permission is hereby granted, free of charge, to any person obtaining a copy
> of this software and associated documentation files (the "Software"), to deal
> in the Software without restriction, including without limitation the rights
> to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
> copies of the Software, and to permit persons to whom the Software is
> furnished to do so, subject to the following conditions:
>
> The above copyright notice and this permission notice shall be included in
> all copies or substantial portions of the Software.
>
> THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
> IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
> FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
> AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
> LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
> OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
> THE SOFTWARE.
