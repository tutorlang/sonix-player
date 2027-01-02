# Sonix Player（海贝 R1 中文版 + 网易云音乐）

基于 [Sonix Player](https://github.com/Tartarus6/sonix-player) v1.3.4 的分支，为海贝 R1 增加了**中文歌名拼音排序**、**中文拼音输入法**和**网易云音乐**。

> ⚠️ 这里的固件只适用于**海贝 R1**，不要刷到 R3 Pro II。

## 最新固件

[v1.3.4-pinyin.1-netease.42 - 中文拼音输入法 + 网易云音乐（R1 测试版）](https://github.com/tutorlang/sonix-player/releases/tag/v1.3.4-pinyin.1-netease.42)

- 文件：`r1.upt`
- 大小：44,922,880 字节
- SHA-256：`0ee526afb85081607105fbf368f78aeb05baa3c7b2bd57ae098d3862e6b94f4d`
- 状态：登录、榜单 / 我喜欢的音乐 / 我的歌单、长按喜欢、六档音质（无损 FLAC / Hi-Res / 超清母带）、缓存显示与手动清理、500 首列表均已在实机（海贝 R1）验证；**.27 – .42 的改动尚未实机验证**：网易云首页改成方形磁贴与专属彩色图标、搜索分类（单曲 / 歌手 / 专辑 / 歌单）、我的音乐云盘、搜索历史、列表分页只在滑到底时加载、点歌即播、搜索页拼音候选条、声场 3D 模式（对侧 / 前方 / 广阔，ITD + 头影 + 耳廓共鸣 + 小房间混响）、桌面浏览器 UA、上一首键设置、移除 GB/GBC 模拟器与听歌统计。
- 上一版：[v1.3.4-pinyin.1-netease.41](https://github.com/tutorlang/sonix-player/releases/tag/v1.3.4-pinyin.1-netease.41)（.42 = .41 + 修复听歌统计歌手/流派排行 SQL：数据源已带别名 `PC` 却又写了一次别名导致查询失败）；再往前 [v1.3.4-pinyin.1-netease.40](https://github.com/tutorlang/sonix-player/releases/tag/v1.3.4-pinyin.1-netease.40)（.41 = .40 + 听歌统计的歌手/流派按曲库「拆分艺术家 / 拆分流派」设置拆分后分别累计）、[v1.3.4-pinyin.1-netease.39](https://github.com/tutorlang/sonix-player/releases/tag/v1.3.4-pinyin.1-netease.39)（.40 = .39 + 移除 GB/GBC 模拟器，原位置改为听歌统计）、[v1.3.4-pinyin.1-netease.38](https://github.com/tutorlang/sonix-player/releases/tag/v1.3.4-pinyin.1-netease.38)、[v1.3.4-pinyin.1-netease.37](https://github.com/tutorlang/sonix-player/releases/tag/v1.3.4-pinyin.1-netease.37)、[v1.3.4-pinyin.1-netease.36](https://github.com/tutorlang/sonix-player/releases/tag/v1.3.4-pinyin.1-netease.36)、[v1.3.4-pinyin.1-netease.35](https://github.com/tutorlang/sonix-player/releases/tag/v1.3.4-pinyin.1-netease.35)、[v1.3.4-pinyin.1-netease.34](https://github.com/tutorlang/sonix-player/releases/tag/v1.3.4-pinyin.1-netease.34)、[v1.3.4-pinyin.1-netease.33](https://github.com/tutorlang/sonix-player/releases/tag/v1.3.4-pinyin.1-netease.33)、[v1.3.4-pinyin.1-netease.32](https://github.com/tutorlang/sonix-player/releases/tag/v1.3.4-pinyin.1-netease.32)、[v1.3.4-pinyin.1-netease.31](https://github.com/tutorlang/sonix-player/releases/tag/v1.3.4-pinyin.1-netease.31)、[v1.3.4-pinyin.1-netease.29](https://github.com/tutorlang/sonix-player/releases/tag/v1.3.4-pinyin.1-netease.29)、[v1.3.4-pinyin.1-netease.28](https://github.com/tutorlang/sonix-player/releases/tag/v1.3.4-pinyin.1-netease.28)、[v1.3.4-pinyin.1-netease.27](https://github.com/tutorlang/sonix-player/releases/tag/v1.3.4-pinyin.1-netease.27)


## 实机截图

以下为海贝 R1 实机截图：

| 网易云音乐 | 中文拼音搜索 | 听歌统计 |
| --- | --- | --- |
| <img src="docs/screenshots/netease-home.png" width="230" alt="网易云音乐首页" /> | <img src="docs/screenshots/search-pinyin.png" width="230" alt="中文拼音搜索" /> | <img src="docs/screenshots/listening-stats.png" width="230" alt="听歌统计" /> |
| 网易云音乐首页（磁贴入口） | 中文拼音输入与候选词 | 听歌统计（时长 / 播放数 / 歌手排行） |

| 流媒体 | 电子书阅读 |
| --- | --- |
| <img src="docs/screenshots/streaming.png" width="230" alt="流媒体入口" /> | <img src="docs/screenshots/ebook.png" width="230" alt="电子书阅读" /> |
| 流媒体：网易云音乐 / 电台 / 播客 | 电子书阅读（中文字体正常显示） |

## 主要功能

- **中文拼音排序**：歌手、歌名、专辑按拼音首字母与完整拼音排序，并归入 A–Z 索引条；已有媒体库第一次启动时会在后台自动重建排序键。
- **中文拼音键盘「中文（拼音）」**：全拼输入，候选条显示常用单字和词组（词库约 3.9 万条）；边打边出词，候选可翻页；空格或确认键自动选第一个候选；「中/英」一键切换；密码框自动按英文处理。
- **网易云音乐（测试版）**：
  - 首页为一页 2×3 的**方形磁贴**（与主菜单、音乐页同一套卡片，多出的一行滚动查看），每块磁贴都有自己的彩色插画图标：每日推荐、排行榜、我喜欢的音乐、我的歌单、搜索、我的音乐云盘、音质、缓存、网易云账号；后三块磁贴直接显示当前状态。
  - 扫码登录（登录状态保存在设备上，重启后仍有效）。
  - 每日推荐（登录后是个人化列表）、排行榜（全部榜单）、我喜欢的音乐、我的歌单（账号自己的与收藏的）、**我的音乐云盘**（需登录，按上传的原始音质播放，最容易听到 FLAC）。
  - 搜索顶部可切换**单曲 / 歌手 / 专辑 / 歌单**：歌手可进其歌曲列表，专辑可进曲目列表，歌单一键打开；换分类会用当前关键词自动重搜。
  - **最近搜索**：搜索过的关键词保存在设备上（最多 8 条，重复搜的会提到最前），在搜索框下方以词条列出，点一下即可重新搜索；标题右侧「清空」可一键清除记录。
  - 歌曲列表**分页加载**：一页 100 首、一页一个请求，打开列表只等第一页；底部显示「继续上滑加载更多」，**只有把列表滑到底才取下一批 100 首**（之后每滑到底一次再取 100 首），最多累计 500 首。搜索、歌手、榜单、歌单、我喜欢的音乐、云盘都是这样。点歌时不会在后台去取后面的页；之后滑出来加入列表的行会接到播放队列末尾，连续播放仍能播到它们。
  - 在任意歌曲列表**长按**一行可喜欢 / 取消喜欢。
  - 音质六档循环：标准 128k / 较高 192k / 极高 320k / 无损 FLAC / Hi-Res / 超清母带。账号或歌曲没有更高音源时服务端会自动降级并照常播放；无损及以上需要黑胶会员。
  - 缓存：边下载边播放，缓存写在 `.local/netease-cache`；网易云首页的「缓存」一行显示已用空间，点按确认后可手动清理。缓存会在关机 / 升级 / 恢复出厂时自动清空。
- **声场 3D**（音乐设置 → 声场）：宽幅（原立体声宽度，1.00 原样、最大 2.50）之外新增「对侧 / 前方 / 广阔」三种耳机 3D 模式，强度 0–100%（默认 80%）：对侧是 0.75 ms 跨耳延迟 + 头部阴影（两极点 1.2 kHz）的超立体声抵消（侧向 2.04 倍、抵消 0.60），再加 4 条侧向早期反射（9.3 / 14.1 / 19.7 / 27.1 ms，无反馈，湿声 0.70）把声像推到耳外两侧；前方是 0.35 ms / 1.8 kHz 头影的交叉馈送（馈送 0.80，侧向收窄到 0.68），广阔是四条梳状（反馈 0.82）+ 两条全通的小房间混响（湿声 0.64，尾音约 0.9 s）；三种都带 0.4–3 kHz 耳廓共鸣与 120 Hz 以下低音补偿，开关前后的响度已拉平（不再「开了只是变小」）；3D 链在 1/4 满刻度上运算（12 dB 余量）并在出口带一级 256 帧（48 kHz 约 5 ms）前瞻峰值限幅：上限 0.9 满刻度，增益由进来的峰值包络决定（瞬时起效、约 80 ms 释放、再做 16 帧平滑），只随包络走而不随波形逐采样抖动，所以满刻度的音乐既不会被削波，持续的大声弦乐也不会被削成失真。开关打开时若宽度仍是 1.00 会自动设为 1.30；开启任一种 3D 模式时交叉馈送自动跳过。
- **听歌统计**（更多 → 听歌统计）：按今天 / 最近 3 天 / 最近一周 / 最近一月 / 最近一年 / 全部统计收听时长、播放次数、曲目数，以及最常听歌手、流派、专辑、格式和最常使用的输出设备（耳机孔 / 蓝牙耳机 / 有线 DAC / 蓝牙 DAC）；歌手与流派遵循曲库的拆分设置（同一首合唱会分别给每位歌手记一次播放）。「全部」沿用已有的累计播放次数；按日期筛选的播放与输出时长从 .40 起累计，系统时间不正确时不记录。
- **其他**：已移除 Tidal / Qobuz 以及 GB / GBC（Gearboy）模拟器（内核、页面、存档、入口和构建依赖均已删除）；播客、电台与 Last.fm 仍保留可用。
- 其余功能沿用上游：常见音频格式（含 FLAC / APE / DSD / Opus 等）、蓝牙、Wi‑Fi、AirPlay / DLNA、封面歌词、电子书等。

## 刷机步骤

1. 先给播放器充电，电量保持在 30% 以上。
2. 把 `r1.upt` 复制到 microSD 卡根目录。
3. 在播放器里打开：**设置 → 系统 → 更新固件 → 从 SD 卡**（原厂系统则用原厂的「从 SD 卡升级固件」）。
4. 等待屏幕出现 “Upgrading...” → “Succeeded”，然后会自动重启。

## 刷机失败怎么恢复

1. 长按电源键 15 秒以上，强制关机。
2. 把**海贝原厂 R1 固件**改名为 `r1.upt`，放到 SD 卡根目录（卡上不要留其他 `r1.upt`）。
3. 插卡开机，设备会自动重刷原厂固件，完成后自动重启。

## 中文输入法怎么用

- 界面语言是简体中文时，键盘默认就是「中文（拼音）」。
- 其他界面语言：**设置 → 键盘 → 键盘布局**，把「中文（拼音）」加进去并置顶。
- 键盘上的「中/英」键用来切换拼音和英文。
- 输入拼音（例如 `yiny`、`yinyue`、`zhongguo`、`xianzai`），候选条会显示单字和词组；空格或确认键会选第一个候选；`>` 翻页。
- 想输入英文小写时，按「英」切到英文模式；密码框会自动按英文处理。

## 网易云音乐怎么用

- 入口在流媒体 / 网易云音乐页面（与播客、电台在同一处）。
- 首页是九块方形磁贴（每日推荐 / 排行榜 / 我喜欢的音乐 / 我的歌单 / 搜索 / 我的音乐云盘 / 音质 / 缓存 / 网易云账号），前六块滚动可见。
- **网易云账号**：点按进入登录页，用手机网易云音乐 App 扫码并确认；登录成功会显示昵称。点按已登录的账号可以退出登录。
- **音质**：点按循环切换六档；选中后对之后拉取的歌曲生效，之前已缓存的歌曲按原档位播放（缓存按档位分开存）。日志里会写明「请求哪一档 / 实际给到哪一档 / 格式 / 码率」。
- **长按喜欢**：在任意歌曲列表里长按一行，即加入或移除「我喜欢的音乐」。
- **缓存**：显示 `.local/netease-cache` 已用空间，点按 → 确认 → 清理。正在下载的文件会保留，正在播放的歌曲不受影响。
- **我的音乐云盘**：磁贴进入（需登录），列出你上传到网易云云盘的歌，按上传文件本身的音质播放。
- **最近搜索**：搜索框下面列出最近 8 次搜索，点词条直接再搜一次；「清空」会先确认再清除。
- **上一首键**：音乐设置 → 播放 → 上一首键，可选「3 秒内重播本曲」（原上游规则）或「总是上一首」。
- **声场**：音乐设置 → 声场，先选「宽幅 / 对侧 / 前方 / 广阔」，再用下面的滑块调宽度（宽幅）或强度（3D 模式）。
- 说明：网易云走的是非官方接口，可能随服务方调整而失效；VIP 与版权受限曲目能否播放、能到哪一档取决于账号和服务方。缓存不跨重启（关机自动清空）。

## 源码与构建

- 功能分支：[feat/netease](https://github.com/tutorlang/sonix-player/tree/feat/netease)（含拼音排序、中文输入法与网易云音乐改动）
- 默认分支 `main` 里放着 GitHub Actions 构建工作流 `Build R1 firmware (zh pinyin IME)`，只有改动工作流文件才会触发构建（`RELEASE_TAG` 控制发布版本号）
- 词库生成脚本：`sonix-player/tools/gen_pydict.py`（数据来自 pinyin-data、phrase-pinyin-data、jieba，均为 MIT 许可）
- 构建记录：[GitHub Actions](https://github.com/tutorlang/sonix-player/actions)
- 发布说明里各版本改动见 [Releases](https://github.com/tutorlang/sonix-player/releases)

## 更多

- 功能清单（英文）：[FEATURES.md](FEATURES.md)
- 上游项目：[Tartarus6/sonix-player](https://github.com/Tartarus6/sonix-player)
- 完整上游 README（英文）：[README-upstream.md](README-upstream.md)
- 许可证：GPLv3，见 [LICENSE](LICENSE)
