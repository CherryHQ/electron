# Cherry Studio 自定义补丁说明

本目录用于集中管理 Cherry Studio 对上游子仓库（如 Chromium、Node.js、V8 等）的定制补丁，与 Electron 官方 `patches/` 目录完全隔离，以降低后续定期升级上游 Electron 版本时的 rebase 冲突。

## 工作机制

`DEPS` 中的 `patch_chromium` hook 会按顺序调用 `script/apply_all_patches.py`：

1. 先应用官方补丁：`src/electron/patches/config.json`
2. 再叠加本目录补丁：`src/electron/patches/cherry/config.json`

`apply_all_patches.py` 对同一个 `config.json` 内的条目会并发执行 `git am`，因此同一个 `repo` 在 `patches/cherry/config.json` 中最多只能出现一次；跨文件的第二轮调用则是顺序执行，确保自定义补丁始终叠加在官方补丁之后。

## 如何添加自定义补丁

1. 在 `patches/cherry/config.json` 中登记目标仓库，例如：

   ```json
   [
     { "patch_dir": "src/electron/patches/cherry/chromium", "repo": "src" }
   ]
   ```

2. 创建对应的补丁目录与索引文件（例如 `patches/cherry/chromium/.patches`）。
3. 在目标子仓库（如 `src/`）中修改代码并执行 `git commit`。
4. 导出补丁到本目录：

   ```sh
   script/git-export-patches -o src/electron/patches/cherry/chromium
   ```

## 定期升级上游版本流程

1. 拉取目标上游 Tag：

   ```sh
   git fetch upstream refs/tags/vX.Y.Z:refs/tags/vX.Y.Z
   ```

2. 将 `cherry` 分支变基到新 Tag：

   ```sh
   git rebase vX.Y.Z
   ```

3. 同步依赖并验证 `patches/cherry/` 中的补丁是否都能无冲突应用：

   ```sh
   gclient sync --with_branch_heads --with_tags
   ```
