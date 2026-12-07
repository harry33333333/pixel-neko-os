# Neko Browse

在桌面双击 **Neko Browse**，在地址栏输入 `http://主机[:端口]/路径`（域名目前只接受 ASCII，包括已转换为 Punycode 的域名）。若省略 `http://`，按 HTTP 打开。浏览器在 Ring 3 的独立 PXE 进程运行，使用原生 RGB32 可调整大小的窗口。`Ctrl+L` 选中地址，`F5` 刷新，`Esc` 停止加载。支持前进、后退、主页、链接、键盘或鼠标滚动。

这是静态 **HTTP 预览**，适合局域网文档和测试页，不适合登录或传输敏感信息。它不加载样式表、图片、字体或脚本，不发送 Cookie；不支持 HTTPS、表单或现代 Web API。HTML 只布局有限的文字、标题、列表和链接，不能运行大多数现代网站。仅支持未压缩的 UTF-8 HTML / 纯文本及分块传输；单次响应（含 HTTP 头）最多 64 KiB。

## 下一步的可移植组件

| 组件 | 许可证 | 适用性 |
| --- | --- | --- |
| [LiteHTML](https://github.com/litehtml/litehtml) | [BSD-3-Clause](https://github.com/litehtml/litehtml/blob/master/LICENSE) | 推荐作为下一阶段的 HTML/CSS 布局引擎。需要 C++ 标准库移植、Gumbo（Apache-2.0）以及 PXE 的 `document_container` 字体、绘图、图片和资源加载适配。它不是完整浏览器。 |
| [QuickJS](https://bellard.org/quickjs/) | [MIT](https://github.com/bellard/quickjs/blob/master/LICENSE) | 可嵌入 JS 引擎；不提供 HTML DOM、Fetch、事件循环或 Web API。需要把脚本执行与页面布局接起来，并给每个页面隔离存储和网络权限，设置内存、栈及执行时限。 |
| [Ladybird](https://github.com/LadybirdBrowser/ladybird) | [BSD-2-Clause](https://github.com/LadybirdBrowser/ladybird/blob/master/LICENSE) | 作为独立浏览器更完整，但需要成熟的用户态运行时、图形与多进程设施，不能作为当前 freestanding PXE 的直接移植。 |
| [NetSurf](https://www.netsurf-browser.org/about/) | GPLv2 | 虽然有 framebuffer 前端，许可证不符合本项目新增浏览器组件的要求。 |

首要的兼容性缺口是传输层：需要可重用的 TCP 流、证书验证、可信根证书、可靠时钟和安全随机数，才能加入 HTTPS。LiteHTML 与 QuickJS 可以分开移植；即使两者都接入，也不等于具备主流现代站点兼容性。
