# 提交说明约定

提交说明的标题和正文统一使用英文，采用以下格式：

```text
<type>(<scope>): <summary>

- <change description>
- <change description>
```

- `scope` 可选；省略时同时省略括号，格式为 `feat: <summary>`。
- `summary` 简洁描述本次提交的主要改动，使用英文动词原形开头，不加句号。
- 标题与正文之间空一行，正文使用 `- ` 开头的英文列表，每项描述一项实际改动，使用英文动词原形开头。
- 提交说明应与当前提交的实际范围一致。库和应用层分别提交时，应分别编写说明，不混入其他仓库或未包含在该提交中的改动。

## `type` 类型说明

`type` 参照 Conventional Commits 约定选择，务必反映改动是否对用户或调用方可见：

| `type` | 适用场景 | 对外可见 |
| --- | --- | --- |
| `feat` | 新增用户或调用方可感知的功能、接口 | 是 |
| `fix` | 修复缺陷、异常行为或兼容性问题 | 是 |
| `perf` | 不改变功能但带来明显性能、启动、内存或体积改善 | 是 |
| `refactor` | 不改变外部行为的内部代码结构调整 | 否 |
| `docs` | 仅修改文档或注释 | 否 |
| `style` | 代码格式、空白、命名风格调整（不影响逻辑） | 否 |
| `test` | 新增或修改测试 | 否 |
| `build` | 构建脚本、依赖或打包配置调整 | 否 |
| `ci` | CI/CD 工作流配置调整 | 否 |
| `chore` | 其他不归入上述类别的日常维护 | 否 |
| `revert` | 回滚先前的提交 | 视原提交而定 |

- 破坏性变更：在 `type` 或 `type(scope)` 后加 `!`（如 `feat!:`、`feat(api)!:`），用于移除或修改不兼容的公开接口/行为。
- 避免误标：若重构同时带来了明显提速/瘦身、缺陷修复或新功能，应使用 `perf`、`fix` 或 `feat`，不要统一写成 `refactor` 或 `chore`，以免漏出发布说明。
- 纯内部工程修复（如文档、构建脚本、CI）优先使用 `docs` / `build` / `ci`，避免 `fix(docs)` / `fix(build)` / `fix(ci)` 混入面向用户的修复列表。

## 示例

```text
feat: add RTC power-loss detection support

- Read the voltage-low flag during initialization
- Expose a helper to report whether the time may be invalid
- Log a warning when clock state needs recovery
```

带可选范围的标题示例：

```text
feat(rtc): add power-loss detection support
```

示例仅用于展示格式，提交时应按实际改动填写。

## 与自动发布说明的对应关系

[`.github/workflows/build.yml`](../.github/workflows/build.yml) 会按提交标题开头的 `type` 自动生成 Draft Release 正文（参照 Conventional Commits 与 `release-please` 默认约定）：

| 提交标题 | 是否进入 Release Notes | 对应区块 |
| --- | --- | --- |
| `type!:` / `type(scope)!:` | 是（置顶） | `### Breaking Changes` |
| `feat` | 是 | `### Features` |
| `fix` | 是 | `### Bug Fixes` |
| `perf` | 是 | `### Performance Improvements` |
| 其他类型（`refactor`、`docs`、`style`、`test`、`build`、`ci`、`chore`、`revert`） | 否 | 仅见 `Full Changelog` |

- 渲染格式：带 `scope` 时显示为 `- **<scope>:** <summary>`；省略 `scope` 时显示为 `- <summary>`。
- 发布说明不重复列出 `Assets` 中的附件名（如 `.bin`、`SHA256SUMS.txt`），完整提交记录通过底部的 `Full Changelog` 链接查看。
