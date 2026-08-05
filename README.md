# 历史大乱斗普通模式助手

[![CI](https://github.com/realhuhu/history-assistant/actions/workflows/ci.yml/badge.svg)](https://github.com/realhuhu/history-assistant/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/realhuhu/history-assistant?display_name=tag)](https://github.com/realhuhu/history-assistant/releases/latest)
[![License](https://img.shields.io/github/license/realhuhu/history-assistant)](LICENSE)

一个面向 Windows 的非官方研究与自动化项目，用 OCR 识别微信小程序“历史大乱斗”，并按普通模式下 **366,361 套可能触发「千秋万代」的阵容**选择人物。项目只处理普通模式，不包含晋升、主题或其他模式。

本项目不隶属于微信或游戏作者，也不包含小程序源码、图片和其他游戏资源。请遵守游戏规则、平台条款与当地法律；自动化结果不作保证。

稳定版本和 Windows x64 压缩包见 [GitHub Releases](https://github.com/realhuhu/history-assistant/releases)。每个压缩包都附带 SHA-256 校验文件。

## 项目功能

- 识别唯一的 `WeChatAppEx / 历史大乱斗 / Chrome_RenderWidgetHostHWND` 窗口。
- 使用 `PrintWindow` 截图、RapidOCR 识别文本和文本框，再发送窗口消息点击、滚动与拖动。
- 幂等关键点击采用“点击—后台截图/OCR验证—限时重试”；分享属于非幂等操作，只按当前帧文本框点击一次，再用 `untilAny` 等待分享弹窗、次数到账或广告页。所有截图、等待、重试和点击前都会检查微信原生广告覆盖层。
- 支持三级目标：仅 50%、50% 或 10%、全部可能触发千秋万代的 50%/10%/3% 阵容。
- 按当前 Level 下等权的可行阵容数量判断选人、只转阵营、只转笔画或放弃本局。
- OCR 对生僻字误识别提供保守纠错：只有当前阵营/笔画候选池中存在唯一最近人物时才点击。
- 每个完整结算页面都会截图保存到 `output/`；可在界面勾选无限循环，让程序在命中千秋万代后继续运行。
- `history_ui.exe` 提供 Level 下拉框、无限循环复选框、开始/结束按钮和日志区；`auto_history.exe` 适合脚本运行。

## 运行效果

![Level 2 自动运行命中千秋万代的示例](docs/assets/auto_history-success-example.png)

> Level 2 自动运行示例：第 138 局完成六人阵容并命中“千秋万代”，结算截图自动保存到 `output/`。

## 运行演示

<video src="docs/assets/auto_history-demo.mp4" controls preload="metadata" poster="docs/assets/auto_history-demo-poster.png" width="900">
  当前 Markdown 阅读器不支持内嵌视频，请使用下方链接观看。
</video>

[![auto_history.exe 普通模式运行演示](docs/assets/auto_history-demo-poster.png)](docs/assets/auto_history-demo.mp4)

[▶ 直接打开 `auto_history.exe` 示例视频（MP4，约 22 秒）](docs/assets/auto_history-demo.mp4)

## 普通模式游戏规则

### 1. 组建六人朝堂

一局需要依次填满六个位置：

| 位置 | 主要含义 |
| --- | --- |
| 君主 | 朝堂核心 |
| 丞相 | 治理与辅政 |
| 主帅 | 统军与战略 |
| 谋臣 | 谋略与枢机 |
| 先锋 | 冲阵与武力 |
| 使节 | 外交与声望 |

每次抽签产生一个“阵营 × 去姓笔画”组合。去姓笔画分为 `1-8`、`9-11`、`12-14`、`15以上` 四档；游戏从对应人物池列出候选。人物只能放到源码规定的允许位置，已入朝人物不能重复选择。

普通模式初始有 1 次免费重转，可以只转阵营或只转笔画。游戏界面还提供每局一次的分享奖励和广告奖励；本项目只使用免费次数与分享奖励，最多建模 2 次重转，不主动观看广告、不选择联系人、不实际发送分享消息。若微信意外打开广告页，程序会后台 OCR 并点击“关闭”；未看完时再点击确认框的“放弃”，随后等待小程序恢复。对局状态仍一致时继续当前局，状态失效时自动放弃本局并重开；只有关闭或恢复失败时才停止并保存诊断。

### 2. 羁绊与国策

人物组合可能激活羁绊。普通模式共有 16 条国策：

> 无为而治、迁都固本、屯田积谷、重商惠工、远交近攻、尊王攘夷、休养生息、以战养战、科举取士、变法图强、尚武强兵、重农轻商、君权分置、卧薪尝胆、合纵连横、藩镇割据。

国策会影响臣属发挥或其他结算内容，但不进入普通模式“千秋万代”的原始均分、升级前霸业值与随机触发判定。因此同一阵容选择任意国策，千秋万代概率都不变；自动化固定选择最容易稳定识别的“无为而治”。

### 3. 评分与九个结局

人物具有六维能力，不同位置采用不同权重。引擎先计算每人的位置分，应用会影响原始能力的有效羁绊，再取六人原始均分。普通模式的基础结局如下：

| 羁绊修正后原始均分 | 基础结局 | 显示霸业值区间 |
| --- | --- | --- |
| ≥ 79.73 | 一统天下 | 90.0～95.9 |
| 77.51～79.72 | 问鼎中原 | 80.0～89.9 |
| 76.08～77.50 | 半壁江山 | 70.0～79.9 |
| 74.67～76.07 | 一方诸侯 | 60.0～69.9 |
| 73.07～74.66 | 据地称雄 | 50.0～59.9 |
| 71.25～73.06 | 偏安一隅 | 40.0～49.9 |
| 68.76～71.24 | 霸业未成 | 30.0～39.9 |
| < 68.76 | 昙花一现 | 0～29.9 |

“千秋万代”不是普通的固定分段。阵容必须先达到“一统天下”，再按升级前霸业值进行一次随机升级：

| 羁绊修正后原始均分 | 升级前霸业值 | 千秋万代概率 |
| --- | --- | --- |
| 83.90～85.30 | 93.0～93.9 | 3% |
| 85.31～86.71 | 94.0～94.9 | 10% |
| ≥ 86.72 | 95.0～95.9 | 50% |

触发后结局变为“千秋万代”，显示霸业值进入 96.0～99.9。这里的 **50% 是已经凑齐目标阵容后的单次结算概率**，不是从空阵容开始一局就有 50% 成功率。

## 全部 323 套 50% 阵容

完整数据见 [data/普通模式千秋万代50%组合_不含国策.csv](data/普通模式千秋万代50%组合_不含国策.csv)。CSV 已校验为 323 行、323 套唯一阵容，所有行的千秋万代概率均为 50%。

字段依次为：`序号`、`君主`、`丞相`、`主帅`、`谋臣`、`先锋`、`使节`、`生效羁绊`、`原始均分`、`升级前霸业值`、`千秋万代概率`、`触发后霸业值`。

数据范围：

| 指标 | 最小值 | 最大值 |
| --- | ---: | ---: |
| 原始均分 | 86.72 | 88.24 |
| 升级前霸业值 | 95.0 | 95.9 |
| 触发后霸业值 | 98.7 | 99.9 |

最高分的前五套如下；每一套都可以搭配上述任意一条国策：

| 君主 | 丞相 | 主帅 | 谋臣 | 先锋 | 使节 | 生效羁绊 | 原始均分 | 触发后 |
| --- | --- | --- | --- | --- | --- | --- | ---: | ---: |
| 李世民 | 管仲 | 岳飞 | 魏征 | 项羽 | 诸葛亮 | 直言敢谏 | 88.24 | 99.9 |
| 李世民 | 房玄龄 | 岳飞 | 杜如晦 | 项羽 | 诸葛亮 | 房谋杜断 / 贞观之治 | 88.23 | 99.9 |
| 李世民 | 姬旦 | 岳飞 | 魏征 | 项羽 | 诸葛亮 | 直言敢谏 | 88.14 | 99.9 |
| 李世民 | 魏征 | 岳飞 | 吕尚 | 项羽 | 诸葛亮 | 直言敢谏 | 88.10 | 99.9 |
| 李世民 | 管仲 | 岳飞 | 吕尚 | 项羽 | 诸葛亮 | 无 | 88.06 | 99.9 |

三级策略使用同一份完整穷举数据，目标集合逐级累加：

| Level | 接受的千秋万代概率档 | 目标阵容数 |
| ---: | --- | ---: |
| 0 | 50% | 323 |
| 1 | 50%、10% | 15,116 |
| 2 | 50%、10%、3% | 366,361 |

Level 越高越容易完成一套可结算阵容，但单套阵容触发“千秋万代”的概率下限也会从 50% 降到 3%。同一 Level 内的目标阵容等权；运行策略和参数优化均以“正常完成该 Level 接受的任一阵容”的概率为目标。v0.4.0 在 Level 2 中进一步比较每个可选人物的下一抽期望：不仅看当前还兼容多少目标，也看下一次随机落入其余 79 个桶时，平均还能保留多少目标；Level 0/1 继续使用较轻量的兼容目标数量策略。

## 数据来源与可复现性

组合与人物候选字典均由解包后的 `appservice.app.js` 解析和计算，生成器不会读取 `data/heroes.json`。仓库不分发原始 `appservice.app.js`，只保留以下派生结果：

- [data/普通模式千秋万代50%组合_不含国策.csv](data/普通模式千秋万代50%组合_不含国策.csv)：供人阅读和分析的 323 套阵容。
- [data/ordinary_mode_targets.csv.gz](data/ordinary_mode_targets.csv.gz)：366,361 套完整穷举结果的确定性压缩数据。
- [data/strategy_policy.json](data/strategy_policy.json)：程序直接加载的三级紧凑目标索引与 OCR 候选字典。
- [tools/strategy.py](tools/strategy.py)：使用 Python 标准库生成、校验和蒙特卡洛优化策略；直接解析用户自行取得的 `appservice.app.js`，不读取 `heroes.json`。

数据文件的来源哈希、结构和生成假设记录在 [data/README.md](data/README.md)，默认参数的实验设计与结果见 [docs/strategy-tuning.md](docs/strategy-tuning.md)。游戏更新后数据可能失效，应使用新版源码重新审计，而不是继续信任旧策略。

## 直接使用

1. 在微信中打开“历史大乱斗”并停留在可以看到“普通模式”的页面。
2. 保持小程序窗口未最小化，并与助手位于当前 Windows 虚拟桌面；窗口可以被同一桌面的其他窗口遮挡。
3. 运行 `history_ui.exe`，在窗口中选择 Level，并按需勾选“千秋万代后继续循环”，然后点击“开始”；点击“结束”会在当前安全步骤完成后停止。
4. 未勾选无限循环时，命中“千秋万代”后程序停留在结果页；勾选后会保存截图并继续下一局。

每个完整结算页面都会保存到程序目录下的 `output/`。策略主动放弃、窗口/OCR失败或用户安全停止不属于完整结算，不会混入该目录。

自动化不会移动物理鼠标或主动切换前台窗口。为领取第二次重转，它只会关闭本次操作后新出现且标题严格等于“微信发送给”的窗口，不选择联系人、不发送消息。

命令行程序也可以直接运行：

```powershell
auto_history.exe
auto_history.exe --level 1 --max-games 20
auto_history.exe --level 2 --loop
auto_history.exe --level 2 --loop --output .\output --artifacts .\logs
auto_history.exe --level 2 --first-reroll-min-gain 8 --last-reroll-min-gain 8
auto_history.exe --validate-data --level 0
auto_history.exe --help
```

GUI 中的无限循环复选框与命令行的 `--loop` 只改变成功后的行为：未开启时命中“千秋万代”即保留结果并退出；开启后保存截图并点击“再战一局”，持续运行到用户停止或达到 `--max-games`。未命中的完整对局无论是否开启该选项都会继续下一局。`history_ui.exe --level 1 --loop` 仍可用于设置界面控件的初始值。

### 重转策略参数

两个参数只通过命令行设置，GUI 不展示对应控件：

- `--first-reroll-min-gain`：剩余 2 次机会时，重转的平均可行目标数相对直接选人的最低倍率。
- `--last-reroll-min-gain`：剩余 1 次机会时使用的同类倍率。数值越高，策略越倾向保留重转机会并直接选人。

使用训练、验证、独立测试三段蒙特卡洛搜索得到的默认值如下。成功率指从空阵容开始，最终正常填满六个位置且阵容属于当前 Level 目标集合的概率；不包含 OCR/点击失败、分享失败和最后的 50%/10%/3% 随机触发。

| Level | 第一次阈值 | 最后一次阈值 | 独立测试 | 默认策略完成率 | 对照策略完成率 | 相对提升 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 0 | 100 | 100 | 5,000,000 局 | 0.00114% | 0.00058%（旧 `1/1`） | 96.6% |
| 1 | 20 | 100 | 1,000,000 局 | 0.0160% | 0.0101%（旧 `1/1`） | 58.4% |
| 2 | 8 | 8 | 5,000,000 局 | 0.17036% | 0.16876%（v3 同参数） | 0.95% |

Level 2 的一步前瞻另用第二份 5,000,000 局独立样本复验，仍提升 0.58%；两份合计 10,000,000 局为 17,025 对 16,896，配对检验 `p=0.0000199`。这是对已经调优的 v3 策略的小幅增益；`8/8` 相比最早 `1/1` 参数的主要提升仍保留。完整方法和不成功的候选方向见 [策略调优记录](docs/strategy-tuning.md)。

默认参数会随 `--level` 自动加载；通常无需手工指定。高级用户可以在启动 `auto_history.exe` 或 `history_ui.exe` 时覆盖它们，例如 `history_ui.exe --level 2 --first-reroll-min-gain 8 --last-reroll-min-gain 8`，但界面仍只显示 Level、循环、开始、结束和日志。

默认日志只显示当前局数、每次抽签识别出的阵营/笔画、已有阵容、剩余重转、是否继续和原因。添加 `--verbose` 可输出逐动作 JSON 诊断。

## 从源码构建

### 依赖

- Windows 10/11 x64
- Visual Studio 2019 C++ 工具链（与当前 Qt/OpenCV 构建一致）
- CMake 3.24+
- Qt 5.15.x MSVC 2019 x64
- OpenCV **4.10.0**；推荐官方 Windows 包中的 `opencv_world4100`，也兼容模块化 4100 构建，项目明确拒绝混用 4.12 等其他版本
- [RapidAI/RapidOCR](https://github.com/RapidAI/RapidOCR) 的 C++/ONNX Runtime 封装源码和模型已内置并静态编译；封装来源为 [realhuhu/rapidOcr](https://github.com/realhuhu/rapidOcr)
- ONNX Runtime 1.20.x Windows x64
- Python 3.9+，仅在校验或重新生成策略时需要；生成器不依赖第三方包

推荐通过环境变量提供依赖目录：

```powershell
$env:HISTORY_QT_ROOT = 'C:\deps\Qt\5.15.2\msvc2019_64'
$env:HISTORY_OPENCV_DIR = 'C:\deps\opencv\build'
$env:HISTORY_ONNXRUNTIME_ROOT = 'C:\deps\onnxruntime-win-x64-1.20.1'

cmake -S . -B build -G 'Visual Studio 16 2019' -A x64
cmake --build build --config Release --target auto_history history_ui --parallel
```

可执行文件和所需 DLL、OCR 模型、策略文件会放到 `build\bin\Release\`。所有依赖也可以改用同名 `-D` CMake 参数传入；仓库不再依赖任何作者机器的绝对路径。

### 重新生成策略

只有在审计新版游戏或修改目标组合时才需要执行：

```powershell
cmake -S . -B build-regenerate -G 'Visual Studio 16 2019' -A x64 `
  -DHISTORY_REGENERATE_STRATEGY=ON `
  -DHISTORY_APPSERVICE_SOURCE='C:\path\to\appservice.app.js'

cmake --build build-regenerate --config Release --target history_ui --parallel
python tools\strategy.py generate `
  --source 'C:\path\to\appservice.app.js' `
  --targets 'data\ordinary_mode_targets.csv.gz' `
  --out 'strategy_policy.json'

python tools\strategy.py validate
python tools\strategy.py monte-carlo --level 2 --jobs 4
```

生成过程直接解析 `appservice.app.js` 内嵌的运行时人物与阵营模块，将完整穷举数据编码为人物索引，并记录三个 Level 的概率档与数量。运行时只允许“选人、只转阵营、只转笔画、重新开始”，不会生成界面不存在的整轮重转动作。

## 项目结构

```text
src/auto/                自动化状态机与策略加载
src/flow/                窗口、截图、OCR、后台输入底层
src/ui/                  简洁图形界面
src/third_party/rapidocr 内置 RapidOCR C++ 封装源码
src/auto_history.cpp     命令行入口
src/history_ui.cpp       图形界面入口
data/                    完整压缩目标、323 套可读 CSV 与预生成策略
tools/strategy.py        Python 策略生成与校验入口
tools/*.ps1              CI 依赖准备与 Release 打包
```

本地测试、调试入口、IDE 状态、构建产物、截图和运行日志均由 `.gitignore` 排除，不属于公开源码交付。

## 已知限制

- 不支持小程序窗口最小化后的无效截图，也不适配切换到其他 Windows 虚拟桌面后继续运行。
- OCR 和页面状态依赖当前游戏文案与布局；游戏更新可能导致误识别或安全停止。
- 分享奖励是否到账由小程序决定，项目不绕过服务端限制。
- v0.4.0 对 Level 2 使用一步期望前瞻，对 Level 0/1 使用等权兼容目标数量；它能处理 36 万套目标，但仍是高效启发式策略，不宣称是全局数学最优策略。
- 三档阵容集合是特定 `appservice.app.js` 版本的派生研究数据，不承诺长期有效。

## 贡献与许可

更新记录见 [CHANGELOG.md](CHANGELOG.md)，贡献说明见 [CONTRIBUTING.md](CONTRIBUTING.md)，安全与隐私报告见 [SECURITY.md](SECURITY.md)。项目代码按 [MIT License](LICENSE) 发布；Qt、OpenCV、ONNX Runtime、RapidOCR 及 OCR 模型遵循各自许可证，详见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。游戏名称、人物数据、文案和其他派生内容的权利仍属于相应权利人。
