# Sonix Player（海贝 R1 中文版）

基于 [Sonix Player](https://github.com/Tartarus6/sonix-player) v1.3.4 的分支，为海贝 R1 增加了**中文歌名拼音排序**和**中文拼音输入法**。

## 主要功能

- **中文拼音排序**：歌手、歌名、专辑按拼音首字母与完整拼音排序，并归入 A–Z 索引条；已有媒体库第一次启动时会在后台自动重建排序键。
- **中文拼音键盘「中文（拼音）」**：全拼输入，候选条显示常用单字和 5 万条常用词组；边打边出词，候选可翻页；空格或确认键自动选第一个候选；「中/英」一键切换；密码框自动按英文处理。
- **流媒体**：已内置上游 v1.3.4 的 Tidal / Qobuz / Podcast Index / Last.fm 密钥（封存进固件），播客和 Last.fm 可直接使用；Last.fm 登录在设置里扫码。
- 其余功能沿用上游：常见音频格式、蓝牙、Wi‑Fi、AirPlay / DLNA、封面歌词等。
- 说明：流媒体走的是各服务的非官方/第三方接口，可能随服务方调整而失效；VIP 与版权受限的歌曲能否播放取决于账号和服务方。

## 下载固件

最新固件：[v1.3.4-pinyin.1-ime.3 - 中文拼音输入法 + 流媒体（R1 精简版）](https://github.com/tutorlang/sonix-player/releases/tag/v1.3.4-pinyin.1-ime.3)

- 文件：`r1.upt`
- 大小：45,062,144 字节
- SHA-256：`c94b9f31b80ec862dc5218204fae20d57bb2a4fa21a0e0a840779b2f7cc78032`
- ⚠️ 只适用于**海贝 R1**，不要刷到 R3 Pro II。
- 备用：不想要流媒体可以刷 [v1.3.4-pinyin.1-ime.2](https://github.com/tutorlang/sonix-player/releases/tag/v1.3.4-pinyin.1-ime.2)（大小相同，功能只差流媒体密钥）。

## 刷机步骤

1. 先给播放器充电，电量保持在 30% 以上。
2. 把 `r1.upt` 复制到 microSD 卡根目录。
3. 在播放器里打开：**设置 → 系统 → 更新固件 → 从 SD 卡**。
4. 等待屏幕出现 “Upgrading...” → “Succeeded”，然后会自动重启。

如果当前还在原厂系统，也可以用原厂的“从 SD 卡升级固件”。

## 刷机失败怎么恢复

1. 长按电源键 15 秒以上，强制关机。
2. 把**海贝原厂 R1 固件**改名为 `r1.upt`，放到 SD 卡根目录（卡上不要留其他 `r1.upt`）。
3. 插卡开机，设备会自动重刷原厂固件，完成后自动重启。

小提示：这个固件打包时加了 `--strip-debug-tools`，去掉了原厂调试工具，镜像比之前更小、更稳。之前那版 `v1.3.4-pinyin.1-ime.1` 会因为镜像偏大卡在 80%，已经从 Release 删除，请使用上面的 ime.2。

## 中文输入法怎么用

- 界面语言是简体中文时，键盘默认就是「中文（拼音）」。
- 其他界面语言：**设置 → 键盘 → 键盘布局**，把「中文（拼音）」加进去并置顶。
- 键盘上的「中/英」键用来切换拼音和英文。
- 输入拼音（例如 `yiny`、`yinyue`、`zhongguo`、`xianzai`），候选条会显示单字和词组；空格或确认键会选第一个候选；`>` 翻页。
- 想输入英文小写时，按「英」切到英文模式；密码框会自动按英文处理。

## 源码与构建

- 功能分支：[feat/zh-ime](https://github.com/tutorlang/sonix-player/tree/feat/zh-ime)（包含拼音排序和中文输入法）
- 默认分支 `main` 里放着 GitHub Actions 构建工作流 `Build R1 firmware (zh pinyin IME)`
- 词库生成脚本：`sonix-player/tools/gen_pydict.py`（数据来自 pinyin-data、phrase-pinyin-data、jieba，均为 MIT 许可）
- 构建记录：[GitHub Actions](https://github.com/tutorlang/sonix-player/actions)

## 更多

- 功能清单（英文）：[FEATURES.md](FEATURES.md)
- 上游项目：[Tartarus6/sonix-player](https://github.com/Tartarus6/sonix-player)
- 完整上游 README（英文）：[README-upstream.md](README-upstream.md)
- 许可证：GPLv3，见 [LICENSE](LICENSE)
