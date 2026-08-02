# 数据说明

本目录包含普通模式自动化所需的派生数据，不包含小程序原始源码或资源。

## 数据集合

| 文件 | 内容 | SHA-256 |
| --- | --- | --- |
| `普通模式千秋万代50%组合_不含国策.csv` | 323 套便于人工阅读的 50% 阵容 | `6b1715bf43c5388afd31cbec47df6f67f49be21f95437617defbca14a49c16bf` |
| `ordinary_mode_targets.csv.gz` | 366,361 套完整可行阵容的确定性 gzip | `53c963bd0005df1a290ce2da58b0c8060960eb47463965e7b6228afb6ba2a5e8` |
| `strategy_policy.json` | Schema 2 三级紧凑运行策略 | `73f5f3ff32fcf2bbd3609f8bec54515623c29ea2bf1172a57293556acebf305e` |

完整数据解压后各概率档为：

| 概率档 | 本档阵容数 | 累计 Level |
| ---: | ---: | --- |
| 50% | 323 | Level 0：323 |
| 10% | 14,793 | Level 1：15,116 |
| 3% | 351,245 | Level 2：366,361 |

六个位置均非空，人物符合对应允许位置，阵容内人物不重复。国策不进入普通模式千秋万代随机判定，因此数据不为 16 条国策机械复制阵容。

## 策略 Schema 2

- 模式：`normal`。
- 重转：2 次，只允许 `faction` 和 `stroke`。
- OCR 人物候选字典：1,354 人、80 个阵营/笔画桶。
- 人物用 `[名称, 阵营索引, 笔画档]` 编码。
- 目标用 `[六个人物索引, minimumLevel, probabilityPercent]` 编码。
- 运行时按当前 Level 过滤目标；Level 0/1 按等权兼容目标数量选人，Level 2 按下一抽 79 个可能桶的最佳兼容目标数之和选人。
- 三个 Level 的重转判断都使用等权兼容目标数量，不把一步前瞻值混入两个重转阈值。
- 两个重转阈值按 Level 分别设置，默认值及蒙特卡洛测试证据内嵌在 `strategy.rerollParameters.defaultsByLevel`。

策略由 `python tools/strategy.py generate` 直接解析 `appservice.app.js` 生成，不读取 `data/heroes.json`。来源哈希为：

| 来源 | SHA-256 |
| --- | --- |
| `appservice.app.js` | `839ba1d25ffc0075614fb558c622ca3345f168125743937ecb8fdc1c667ed5e0` |
| 完整目标 CSV（gzip 解压内容） | `6a0c149e84c97f80ec93055c648afc9a2e14178ace5f5216fb77bbe8ebcebc06` |

运行 `python tools/strategy.py validate` 会逐套对照压缩 CSV、校验来源哈希、三级数量、人物索引和策略元数据。游戏升级后应重新解析、穷举并复核这些数据。
