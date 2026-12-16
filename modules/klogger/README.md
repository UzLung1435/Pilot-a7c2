# klogger —— CP + AP 日志采集（持续增量 + 配置驱动）

把 A7 C II 两侧日志抓到 SD 卡，按来源分目录，抓哪些由配置文件决定。

- **CP**：`0x000E0000` 的 `GOLK` kprint 缓冲，**一次性**（实测启动后不再增长）；
- **AP**：`/dev/kmsg` 用 detached 线程**持续增量**（fd 常开，每次 read 只拿新记录），
  `/log/AccessLog.*`、`/tmp/kikilog.dat`、`/tmp/log` 按文件大小变化重新复制。

只读：不写 CP、不改 `/log` 和 `/tmp`。

## 目录结构（模块目录 `/pilot/modules/klogger/`）

```
cp/
  cp_log.txt        CP klog 文本（过滤后）
  cp_klog.bin       CP klog 原始字节 [0xC, head)
ap/
  kmsg.txt          AP kernel log（首次含完整 boot log，之后持续追加）
  files/
    AccessLog.dat
    AccessLog.bak
    kikilog.dat
    tmp_log.txt
```

## 配置

把 `config.example.txt` 复制成 `/pilot/modules/klogger/config.txt`（JSON）：

```json
{
  "cp_klog": true,
  "ap_kmsg": true,
  "ap_files": true,
  "interval_ms": 2000,
  "kmsg_max": 4194304,
  "file_max": 2097152
}
```

| 字段 | 默认 | 说明 |
|---|---|---|
| `cp_klog` | true | 是否抓 CP `0xE0000` klog（一次性） |
| `ap_kmsg` | true | 是否持续抓 `/dev/kmsg` |
| `ap_files` | true | 是否复制 `/log`、`/tmp` 下的日志文件 |
| `interval_ms` | 2000 | AP 线程轮询间隔（最小 100） |
| `kmsg_max` | 4 MiB | `kmsg.txt` 上限，达到后停止追加 |
| `file_max` | 2 MiB | 单个文件复制上限 |

配置文件不存在时全部使用默认值（全开）。

## 构建

```sh
cd Pilot
PILOT_MODEL=a7c2 \
PILOT_SYSROOT=/path/to/a7c2-sysroot \
PILOT_CC=aarch64-linux-gnu-gcc \
bash modules/klogger/build.sh
# 产物 build/klogger.so
```

产物依赖 `libpthread.so.0` + `libc.so.6`，符号版本 `GLIBC_2.17`。

## 部署

1. `klogger.so` 放 SD 卡 `/pilot/`；
2. `/pilot/modules.json` 加 `"klogger.so"`；
3. 可选：`config.example.txt` 复制为 `/pilot/modules/klogger/config.txt` 并按需改；
4. 开机后看 `/pilot/modules/klogger/module.log` 与各子目录文件。

## 期望日志

```
klogger start
config: cp_klog=1 ap_kmsg=1 ap_files=1 interval=2000ms
cp: klog head=268
cp: 256 bytes, 11 lines -> cp/cp_log.txt
ap: worker started (kmsg=1 files=1)
ap: /log/AccessLog.dat -> ap/files/AccessLog.dat (N bytes)
ap: /tmp/kikilog.dat -> ap/files/kikilog.dat (N bytes)
klogger done (worker running)
```

`ap/kmsg.txt` 会持续增长（每 `interval_ms` 追加新 kernel 消息），直到
`kmsg_max`。

## 限制

- CP klog 不增长（实测），所以只抓一次；如果以后发现它增长，可以照 AP 的方式
  加线程按 `head` 增量。
- `/dev/kmsg` 的 fd 常开，读走的消息不会再出现；`kmsg.txt` 是 append，重启后
  文件继续增长（不覆盖）。
- 文件日志按大小变化复制；同一大小但内容变化（原地改写）不会触发。
- `console=ttynull0`，AP console 无输出可抓。
