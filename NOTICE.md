[Pilot contributors / Pilot 项目贡献者](https://github.com/Himpq/Pilot/graphs/contributors)

## Research credits / 研究来源与致谢

Pilot and [FireHydrant](https://github.com/Himpq/FireHydrant) have maintained separate repositories. We originally recorded many acknowledgments in FireHydrant. We thank the following researchers and projects for the work that informed ours.

Pilot 与 [FireHydrant](https://github.com/Himpq/FireHydrant) 分仓维护，许多致谢最初记在 FireHydrant。感谢以下研究者与项目为我们的工作提供参考。

| Contributor / 贡献者 | Research and tools / 研究与工具 |
| --- | --- |
| ArcaneLantern & [resaviewsgit](https://github.com/resaviewsgit) (Instagram @resaviews) | ArcaneLantern published [A7 IV OpenGate and 5.7K research](https://github.com/ArcaneLantern/a7iv-open-gate-test) and the [A6700 OpenGate designs](https://github.com/ArcaneLantern/a6700-open-gate-test) referenced by [VideoModes](modules/video_modes/README.md). resaviewsgit shared the initial A6700 port. ArcaneLantern 公开了 A7 IV OpenGate 与 5.7K 研究，以及 VideoModes 参考的 A6700 4K 与 5.76K OpenGate 设计。resaviewsgit 分享了最初的 A6700 移植。 |
| ma1co | [fwtool.py](https://github.com/ma1co/fwtool.py) for firmware extraction and [Sony-PMCA-RE](https://github.com/ma1co/Sony-PMCA-RE) for USB/PTP research. 固件解包、USB/PTP 会话与鉴权研究。 |
| YuuLuo | [a7c2-service-preload](https://github.com/YuuLuo/a7c2-service-preload) (CC BY-SA 4.0). Jiritsu and the `libJit.so` loading path. Jiritsu 通道与 `libJit.so` 加载入口。 |
| MDHan | [a7c2-fl23-macos](https://github.com/MDHan/a7c2-fl23-macos). A7C II FL2/FL3 tooling and workflow documentation, referenced by [Pilot Utils](modules/utils/README.md) FL2/FL3 RAM & color filter support. A7C II FL2/FL3 工具链前端与流程记录，为 Pilot Utils 的 FL2/FL3 RAM 与滤镜热替换提供参考。 |
| xyzhangxin | [Powerful6700](https://github.com/xyzhangxin/sony-a6700-powerful). [Pilot Utils](modules/utils/util_shutter_off.c) draws on Powerful6700's research into how Silent Mode interacts with Shutter Close on Power Off on the A6700. Pilot Utils 的 A6700 关机快门帘功能及其与静音模式的联动参考了 Powerful6700 的研究。 The A6700 FW 2.00 [FTP](modules/utils/util_ftp.c) and [Flexible Exposure](modules/utils/util_flex_exposure.c) implementations also reference menu/setting research and offsets published by Powerful6700 ([GPL-3.0](https://github.com/xyzhangxin/sony-a6700-powerful/blob/main/LICENSE)). FTP 和灵活曝光模式的实现亦参考了该项目公开的菜单、设置及偏移资料。 |
| Mehanna98 | [Project-Wildcard-a6700](https://github.com/Mehanna98/Project-Wildcard-a6700). A6700 Shutter Close on Off research referenced by [Pilot Utils](modules/utils/README.md), and film simulation filter binary presets in [filters/](filters/catalog.json) (GPL-3.0). A6700 关机快门帘研究参考，以及 [filters/](filters/catalog.json) 中的胶片模拟滤镜预设二进制权重来源（GPL-3.0）。 |
| Aestate | [A7R5-Toolbox](https://github.com/Aestate/A7R5-Toolbox). Auto Subject Recognition function list (`auto.txt`) and A7CR/A7R5 auto-recognition research that helped locate and cross-reference factory scheduling, multi-box grouping, and subject arbitration routines. 自动主体识别移植函数清单（`auto.txt`）与 A7CR/A7R5 自动识别研究，为定位与交叉验证原厂调度、多目标框分组及主体仲裁逻辑提供了重要参考。 |
| kmod-midori | [CatShare](https://github.com/kmod-midori/CatShare). Open-source Mutual Transfer Alliance (MTA) protocol implementation referenced by [Pilot Share](modules/pilot_share/README.md) for BLE discovery, GATT handshake, and Wi-Fi Direct HTTPS/WebSocket photo transfer. 开源互传联盟（MTA）协议实现，为 [Pilot Share](modules/pilot_share/README.md) 的 BLE 发现、GATT 握手及 Wi-Fi Direct HTTPS/WebSocket 照片直传提供参考。 |
| JackZhou16 | [a7c2-tools](https://github.com/JackZhou16/a7c2-tools) ([PolyForm Noncommercial 1.0.0](https://polyformproject.org/licenses/noncommercial/1.0.0)). A7C II 2.01 rear-LCD screen colour research: CP cave / VPH hook windows, daylight-locus white point, Gamma49 and Matrix2 model, and the 7-step colour temperature / 16 colour-profile tables. [Screen Colour](modules/screen_color/README.md) regenerates its tables from that model and uses it with MenuUI/SigmaUI controls instead of the original native-menu injection. a7c2-tools 的 A7C II 后背 LCD 屏幕色彩研究：CP 洞穴与 VPH 钩子窗口、白点/伽马/矩阵模型及 7 档色温、16 档色彩模式数据，为 [Screen Colour](modules/screen_color/README.md) 提供依据；本项目改用 MenuUI/SigmaUI 控制，不使用其原生菜单注入。 |
| JackZhou16 (six-slot runtime) | [a7c2-tools](https://github.com/JackZhou16/a7c2-tools) ([PolyForm Noncommercial 1.0.0](https://polyformproject.org/licenses/noncommercial/1.0.0)). Six custom Creative Look runtime design: `runtime-v1.json` AP converter templates, CP helper / FNV checker layout, and the 1215 B native-5x9x9-s7-planar correction table format. [Creative Look](modules/creative_look/README.md) rebuilds a relocated runtime at runtime in RAM and replaces jackZhou's native/resource-file changes with Pilot's MenuUI, SigmaUI, and RID title overrides. 六自定义创意外观运行时转换模板、CP helper/FNV 校验结构与 1215B 网格格式来源于 a7c2-tools；本项目的 Creative Look 模块仅做运行时内存写入，菜单与标题改用 Pilot MenuUI/SigmaUI 及 RID 覆盖。 |

### Missing a reference?

If a credit is missing or incomplete, email [himpq@himpqblog.cn](mailto:himpq@himpqblog.cn). A link or research note is enough. You’re welcome to share your own work or point us to someone else’s. We’ll review submissions and update the credits regularly.

### 补充研究来源

如果你发现研究来源有遗漏或署名不完整，欢迎发邮件至 [himpq@himpqblog.cn](mailto:himpq@himpqblog.cn)。只需发来链接或研究资料，无需额外说明。你可以分享自己的成果，也可以替其他研究者补充来源。我们会定期核对并更新署名。

---

# A Few Words for the Open-Source Community

*December 14, 2026*

We believe that our firmware research and software development have placed Pilot among the projects at the forefront of reverse engineering for Sony's fourth-generation APS-C cameras, and perhaps within the broader fourth-generation Sony camera ecosystem.

However, it is deeply disheartening to see projects build upon our research, memory offsets, and implementations — sometimes reproducing our work verbatim — without acknowledging the contributions of our community or, in some cases, respecting the applicable license terms.

Even some of our earliest, incomplete, and buggy modules have found their way into other projects without attribution. In other instances, research findings and memory offsets appeared elsewhere shortly after we published them, with no reference to Pilot or the original contributors.

Pilot is a universal, modular framework for Sony cameras, built by photography enthusiasts. We welcome independent implementations, derivative projects, and the reuse of our research. We ask only that the applicable MIT or GPL-3.0 license terms be respected and that meaningful research contributions be properly acknowledged.

This statement is not intended to target any particular individual or project. Nevertheless, in an era where AI-assisted development makes it increasingly easy to reproduce existing research, we believe that independent thinking, technical understanding, and responsible attribution matter more than ever.

Open source is not merely about making code available. It is also about recognizing the people, time, and effort behind it.

We understand that many omissions may be unintentional. Perhaps, five years from now, our repositories will no longer be discoverable. All we hope is that somewhere, on someone's disk, the names of those who contributed — ours and those of our fellow researchers — will still remain.

---

# 给开源社区的几段话

*2026 年 12 月 14 日*

我们相信，截至今日，Pilot 在索尼第四代 APS-C 相机逆向工程中的固件研究与软件开发，已经处于该领域的前沿，或许在更广泛的索尼第四代相机逆向生态中也是如此。

然而，令我们深感心寒的是，一些项目使用了我们的研究成果、内存偏移及功能实现，甚至原样复制了我们的内容，却未曾提及社区贡献，部分情况下也未遵守相应的开源许可证条款。

一些早期发布的、尚不完善甚至存在缺陷的模块，也被其他项目复制使用，却未注明来源。还有一些研究成果及内存点位，在我们公开之后不久便出现在其他项目中，而 Pilot 与原始贡献者的名字却未曾出现在相应的研究记录里。

Pilot 是由摄影爱好者共同构建的索尼相机通用模块化框架。我们欢迎独立实现、衍生项目以及对研究成果的复用。我们仅希望相关的 MIT 或 GPL-3.0 许可证条款得到尊重，研究者的实际贡献得到应有的承认。

这些文字并非针对任何特定的个人或项目。然而，在 AI 辅助开发使复现既有研究愈发容易的时代，我们相信，独立思考、技术理解以及负责任的成果溯源，比以往任何时候都更加重要。

开源不仅意味着公开代码，也意味着尊重代码背后的人、时间与付出。

当然，我们理解，许多遗漏或许是无意为之。五年之后，我们的仓库或许已经无处可寻。我们只是希望，在某个人的某块磁盘上，我们与其他研究者的名字，仍能一同留下痕迹。
