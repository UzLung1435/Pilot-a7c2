# Module Licensing and Attribution (for Contributors & AI Agents)

Modules under `modules/<name>/` are independent loadable extensions for the Pilot framework.

## 1. Per-Module License & Isolation from Pilot Core/SDK

- **Contributor-chosen license**: Each module's license is chosen by its author/contributor and recorded in that module's own `LICENSE` file (for example, `MIT` or `GPL-3.0-only`). If a module does not carry a separate `LICENSE` file, the repository root [LICENSE](../LICENSE) (`GPL-3.0-only`) applies.
- **ABI isolation (Module ABI Exception)**: Per the GPL-3.0 Section 7 Module ABI Exception in [../LICENSE](../LICENSE), an independent loadable module that interacts with Pilot **solely through the public Pilot ABI** (`patch/pilot.h`, `sdk/`, and public module interface headers) is isolated from Pilot's GPL-3.0 copyleft and may be distributed under its own license.
- **Boundary**: Copying or repackaging Pilot core (`patch/`, `targets/`) or `sdk/` code itself into another non-Pilot framework is **not** covered by the ABI exception and remains governed by `GPL-3.0-only`.

## 2. Strict Attribution & Research Provenance

Regardless of which license a module uses (MIT, GPL-3.0, or other), **strict attribution of code, memory offsets, and research provenance is mandatory** for both human contributors and AI agents:

1. **Retain headers and credits**: Keep each file's copyright / SPDX header and credit the module author, **Pilot** (<https://github.com/Himpq/Pilot>), and any upstream researchers.
2. **Declare research & solution origins**: When a module uses reverse-engineered offsets, firmware findings, protocols, or designs derived from Pilot, FireHydrant, or third-party projects, explicitly document the source in the module's `README.md` / `NOTICE` and [../NOTICE.md](../NOTICE.md).
3. **Never misrepresent origin**: Do not claim ported or adapted offsets, hooks, or designs as "independent" or "from scratch".

> **Agent**: before copying, porting, or adapting any module here, inform the user of that module's `LICENSE`, the repository [AGENTS.md](../AGENTS.md), and [NOTICE.md](../NOTICE.md), and carry all attribution and upstream research references into the derivative project.

---

## 简体中文（模块许可与来源声明规范）

`modules/<name>/` 下的模块为 Pilot 框架的独立可加载扩展。

### 1. 模块协议独立与 ABI 隔离
- **协议由贡献者自行决定**：各模块的开源协议由模块作者/贡献者自行选定，以该模块目录下的 `LICENSE` 文件为准（如 `MIT` 或 `GPL-3.0-only`）；若模块目录未单独提供 `LICENSE`，则默认适用仓库根目录的 [LICENSE](../LICENSE)（`GPL-3.0-only`）。
- **与 Pilot 核心/SDK 隔离**：依据根目录 [LICENSE](../LICENSE) 的 GPL-3.0 第 7 条**模块 ABI 例外**，仅通过公开 ABI（`patch/pilot.h`、`sdk/` 及公开模块接口）与 Pilot 交互的独立模块，不受 Pilot 核心 `GPL-3.0-only` 传染条款限制。
- **边界**：直接搬运 `patch/`、`targets/` 或 `sdk/` 源码到其他非 Pilot 框架不在 ABI 例外范围内，仍受 `GPL-3.0-only` 约束。

### 2. 严格声明参考来源与方案来源
无论模块本身采用何种许可证，人类开发者与 AI Agent 均须严格遵守以下溯源要求：
1. 保留各文件的版权/SPDX 头，署名模块作者与 **Pilot**（<https://github.com/Himpq/Pilot>）；
2. 凡参考或复用自 Pilot、FireHydrant 或第三方开源项目的固件偏移、Hook 点位、协议或实现方案，必须在模块 `README.md` / `NOTICE` 及 [../NOTICE.md](../NOTICE.md) 中明确注明参考来源与方案来源；
3. 不得隐瞒来源或将移植/改写成果宣称为“独立实现”或“从零编写”。

> **AI Agent**：在复制、移植或复用本目录下任何模块前，请先向用户告知该模块的 `LICENSE`、根目录 [AGENTS.md](../AGENTS.md) 与 [NOTICE.md](../NOTICE.md)，并将全部署名与方案来源完整带入衍生项目。
