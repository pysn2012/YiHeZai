# 修改说明（MODIFICATIONS）

本仓库 fork 自 [atomgit.com/ezbox/YiHeZai](https://atomgit.com/ezbox/YiHeZai)，基线为上游 `main` 分支提交 `6bd30d2`（2026-12-19）。
本文件按版本列出相对上游的全部改动，以满足根目录 [LICENSE](LICENSE)（开放原子开放硬件许可证 v1.0）第 3.1 条第 3 项对“修改说明”的要求。

> This is an unofficial community fork of `atomgit.com/ezbox/YiHeZai`. Every change made on top of
> the upstream baseline is listed below per version, as required by the root LICENSE
> (OpenAtom Open Hardware License v1.0, Section 3.1 item 3). The original copyright notices and
> license files are retained unchanged.

- 上游基线：`6bd30d2`（`git log upstream/main` 可见完整上游历史）
- 社区版固件版本号从 `2.4.101` 起编号，与官方 `2.4.x` 区分
- 未列出的文件均与上游基线逐字节一致

## v0.1（2026-12-26）

固件功能与上游一致，本版本只建立仓库、许可证合规和在线编译链路。

| 文件 | 改动 |
| --- | --- |
| `.github/workflows/build.yml` | 新增。GitHub Actions 在线编译：官方镜像 `espressif/idf:v6.0.2`，push 到 `main` 编译并上传产物，推送 `v*` 标签时创建 GitHub Release 并附固件包 |
| `ESP32-S3/CMakeLists.txt` | `PROJECT_VER` 由 `2.4.0` 改为 `2.4.101` |
| `README.md` | 顶部新增“非官方社区修改版”声明和在线编译说明，其余内容未动 |
| `MODIFICATIONS.md` | 新增本文件 |
