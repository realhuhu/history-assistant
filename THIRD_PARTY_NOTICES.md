# 第三方组件说明

MIT 许可证只覆盖本仓库原创代码和文档，不替代下列组件自己的许可证。源码仓库不直接分发这些依赖；本地构建会把所需动态库和模型复制到输出目录。发布二进制包的人有责任同时满足对应许可证和通知要求。

| 组件 | 本项目使用范围 | 许可证/说明 |
| --- | --- | --- |
| Qt 5.15 | Core、Gui、Widgets、Windows 平台插件 | 可采用 LGPLv3、GPL 或商业许可；本项目使用动态链接，发布者应按自己选择的 Qt 许可履行义务 |
| OpenCV 4.10.0 | 截图矩阵、图像处理、图像编码 | Apache License 2.0 |
| ONNX Runtime 1.20.x | OCR 模型推理 | MIT License；官方发行包还附带 `ThirdPartyNotices.txt` |
| RapidAI/RapidOCR | OCR 检测、方向、识别模型与实现 | Apache License 2.0；本项目内置 C++/ONNX Runtime 封装所需源码和模型 |
| realhuhu/rapidOcr | 对 RapidOCR 的 C++ 封装 | 由本项目作者封装；来源和基准 commit 记录在 `src/third_party/rapidocr/README.md` |
| Clipper | rapidOcr 内的多边形处理 | Boost Software License 1.0 |
| OCR 模型 | `det.onnx`、`cls.onnx`、`rec.onnx`、字典 | 随 RapidOCR 封装提交，按 RapidOCR 上游 Apache-2.0 许可证及模型来源说明使用 |

游戏名称、人物名、阵营、羁绊、国策、规则文案以及从游戏逻辑派生的组合数据不因本项目采用 MIT 许可证而改变其原有权利归属。本项目对这些内容不主张额外权利，仅以研究与互操作目的记录。
