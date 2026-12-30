# 提交说明约定

提交说明的标题和正文统一使用英文，采用以下格式：

```text
<type>(<scope>): <summary>

- <change description>
- <change description>
```

- `type` 表示改动类型，例如 `feat`、`fix`、`refactor`、`docs` 或 `chore`。
- `scope` 可选；省略时同时省略括号，格式为 `feat: <summary>`。
- `summary` 简洁描述本次提交的主要改动，使用英文动词原形开头，不加句号。
- 标题与正文之间空一行，正文使用 `- ` 开头的英文列表，每项描述一项实际改动，使用英文动词原形开头。
- 提交说明应与当前提交的实际范围一致。库和应用层分别提交时，应分别编写说明，不混入其他仓库或未包含在该提交中的改动。

示例：

```text
feat: integrate RX8130CE into T-Display-P4-Air

- Initialize RX8130CE on the shared I2C bus
- Enable VBAT power switching and configure RTC charging
- Track RX8130CE initialization status
```

带可选范围的标题示例：

```text
feat(rtc): integrate RX8130CE into T-Display-P4-Air
```

示例仅用于展示格式，提交时应按实际改动填写。

## 与自动发布说明的对应关系

[`.github/workflows/build.yml`](../.github/workflows/build.yml) 会按提交标题开头的 `type` 自动生成 Draft Release 正文（参照 Conventional Commits 与 `release-please` 默认约定）。选择 `type` 时务必反映用户是否可感知：

| `type` | 适用场景 | 是否进入 Release Notes | 对应区块 |
| --- | --- | --- | --- |
| `feat` | 新增用户或业务可感知的功能 | 是 | `### Features` |
| `fix` | 修复用户或运行时的缺陷、异常行为 | 是 | `### Bug Fixes` |
| `perf` | 不改变功能但带来明显性能、启动、内存或固件体积改善 | 是 | `### Performance Improvements` |
| `type!:` / `type(scope)!:` | 破坏性变更（可与 `feat`/`fix`/`perf` 等组合） | 是（置顶） | `### Breaking Changes` |
| `refactor` | 不改变外部行为的内部代码结构调整 | 否 | 仅见 `Full Changelog` |
| `docs` / `style` / `test` / `build` / `ci` / `chore` | 文档、格式、测试、构建脚本、CI、杂项维护 | 否 | 仅见 `Full Changelog` |

- 渲染格式：带 `scope` 时显示为 `- **<scope>:** <summary>`；省略 `scope` 时显示为 `- <summary>`。
- 避免误标：如果一次重构顺带带来了明显提速/瘦身、修复了缺陷或新增了功能，应使用 `perf`、`fix` 或 `feat`，不要统一写成 `refactor` 或 `chore`，以免漏出发布说明。
- 纯内部工程修复（如 CI、文档）优先使用 `ci` / `docs` 等类型，避免 `fix(ci)` / `fix(docs)` 混入面向用户的 `Bug Fixes` 列表。
- 发布说明不重复列出 `Assets` 中的附件名（如 `.bin`、`SHA256SUMS.txt`），完整提交记录通过底部的 `Full Changelog` 链接查看。

