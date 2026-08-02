# RapidOCR C++ 封装源码

本目录是项目内置的 RapidOCR C++/ONNX Runtime 封装，用于静态链接 OCR 能力，避免要求使用者另外准备 `rapid_ocr.dll`。

- OCR 上游：[RapidAI/RapidOCR](https://github.com/RapidAI/RapidOCR)
- 本项目采用的 C++ 封装来源：[realhuhu/rapidOcr](https://github.com/realhuhu/rapidOcr)，基准 commit `60ff0d8a6882229b8d06494176998d80f40f0e28`
- 上游许可证：Apache License 2.0，全文见本目录的 `LICENSE`
- `clipper.cpp/.hpp`：Angus Johnson Clipper 6.4.2，Boost Software License 1.0

相对封装仓库基准版本，本项目增加 `OCR_STATIC` 导出宏分支，由顶层 CMake 直接编译为静态库，并修正 MSVC 报告的整数宽度与格式化警告。OCR 模型放在 `data/rapidocr/models`，不会混入 C++ 源码目录。
