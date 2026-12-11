---
workflow_mode: lean
baseline_mode: "off"
standards:
  required_files: []
  forbidden_paths: []
  required_terms: []
  forbidden_terms: []
  required_commands: {}
  path_rules: {}
---

# Attention

本文件是 codestable 技能启动必读的项目注意事项入口。所有 codestable 子技能开始工作前必须读取它。

`workflow_mode` 可取 `lean` 或 `standard`；`baseline_mode` 默认 `off`，只有用户显式运行 baseline init 时才改为 `lean/baseline/regulated`。`standards` 只填写项目 owner 已确认的全局硬约束；空值表示没有对应约束，不让 AI 猜测。依赖方向等局部架构规则用 `path_rules` 的命名 mapping 表达，每条包含 `files` 和可选 `required_terms/forbidden_terms`。

## 项目碎片知识

<!-- cs-note managed: 用 cs-note 维护，新条目按下面分节追加 -->

### 编译与构建

### 运行与本地起服务

### 测试

### 命令与脚本陷阱

### 路径与目录约定

### 环境变量与凭证

### 其他
