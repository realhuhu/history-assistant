# History Assistant Windows x64

这是“历史大乱斗”普通模式 OCR 自动化助手的可运行版本。

## 使用

1. 在微信中打开“历史大乱斗”，停留在能看到“普通模式”的页面。
2. 保持小程序窗口未最小化，并与助手位于当前 Windows 虚拟桌面。
3. 运行 `history_ui.exe`，选择 Level，并按需勾选“千秋万代后继续循环”，然后点击“开始”；点击“结束”会请求安全停止。
4. 未勾选无限循环时，命中“千秋万代”后程序停留在结果页；勾选后会保存截图并继续下一局。

也可以运行 `auto_history.exe --level 2 --loop` 持续执行；执行 `auto_history.exe --help` 查看参数。每个完整结算页面都会保存到 `output/`。

关键操作会重复点击并通过后台截图/OCR确认页面状态，只有达到各操作的总超时后才会安全停止。重转会额外确认免费次数仍未消耗，避免重试误用下一次机会。

各 Level 会自动使用蒙特卡洛优化后的重转阈值。高级用户可通过 `--first-reroll-min-gain` 和 `--last-reroll-min-gain` 覆盖默认值；这两个选项仅供命令行使用，不在 GUI 中显示。

v0.4.0 的 Level 2 会额外评估选人后的下一抽期望，在两份独立的 500 万局配对模拟中都优于上一版；Level 0/1 保持原策略。默认阈值仍为 Level 0 `100/100`、Level 1 `20/100`、Level 2 `8/8`。

v0.4.1 将分享奖励改为一次点击后的 `untilAny` 等待：程序会在分享弹窗、次数到账和广告页之间竞争判断。检测到广告页时立即停止，不观看广告，也不继续发送点击。

v0.4.2 进一步把广告保护提升为全局中断。程序能够识别 Windows 微信使用的全尺寸 `Intermediate D3D Window` 原生广告层；广告延迟出现时，后续截图、重试或点击也会立即停止。

## 包含内容

- `history_ui.exe`：Level、无限循环、开始、结束和日志界面。
- `auto_history.exe`：命令行自动化入口。
- `普通模式千秋万代50%组合_不含国策.csv`：全部 323 套 50% 目标阵容。
- `strategy_policy.json`：包含 323 / 15,116 / 366,361 套三级目标的普通模式运行策略。
- `models/`：RapidOCR 模型和字典。
- `release-manifest.json`：版本、平台与依赖摘要。

RapidOCR C++ 封装已经静态链接，不需要 `rapid_ocr.dll`。OpenCV 使用官方 4.10.0 `opencv_world4100.dll`，ONNX Runtime 为 1.20.1。

## 安全边界

项目不移动物理鼠标、不主动切换前台、不选择分享联系人、不实际发送消息。分享奖励流程只关闭本次新出现且标题严格等于“微信发送给”的窗口。

仅支持普通模式；不支持最小化窗口或切换到其他 Windows 虚拟桌面后继续运行。Level 0/1/2 对应最低 50%/10%/3% 的单套结算触发概率，不是每局成功率。

## 许可

项目代码采用 MIT License。第三方组件、OCR 模型和游戏派生数据的权利与许可证见 `THIRD_PARTY_NOTICES.md` 和 `LICENSE-RapidOCR-Apache-2.0.txt`。

项目主页：https://github.com/realhuhu/history-assistant
