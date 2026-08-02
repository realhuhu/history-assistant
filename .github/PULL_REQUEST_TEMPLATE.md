## 摘要

<!-- 用 1～3 条说明改动结果与原因。 -->

## 验证

- [ ] `python tools/strategy.py validate`
- [ ] Release 配置能够编译 `auto_history` 与 `history_ui`
- [ ] `auto_history.exe --validate-data`
- [ ] 未引入 OpenCV 4.10 以外的运行库

## 安全与隐私

- [ ] 只影响普通模式
- [ ] 未提交小程序源码、账号信息、窗口句柄、日志或未脱敏截图
- [ ] 未新增选择联系人、实际发送消息、切换前台或强杀微信进程的行为
- [ ] 若修改策略或组合，已说明 `appservice.app.js` SHA-256 和复核结果
