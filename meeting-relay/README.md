# 1.75C 会议中转

1.75C 把录音以 16 kHz、16 位、单声道 WAV 分段发给这台电脑。中转合并相邻分片，调用转写和纪要服务，再按配置向飞书群发送纪要和待办。电脑保存 WAV 分片、转写和纪要。

## 启动中转

需要 Python 3.10 或更新版本。核心中转只使用 Python 标准库，可连接任何符合以下格式的服务。

| 服务 | 输入 | 输出 |
| --- | --- | --- |
| 音频转写 | `POST /v1/audio/transcriptions`，表单字段 `model`、`file` | `{"text":"转写内容"}` |
| 会议纪要 | `POST /v1/chat/completions`，JSON 字段 `model`、`messages` | `choices[0].message.content` 中含 `title`、`summary`、`todos` 三个字符串字段的 JSON 文本 |

在此目录打开终端，替换下列示例的服务地址和模型名。需要认证的服务分别通过 `ZONGZHU_ASR_KEY` 和 `ZONGZHU_CHAT_KEY` 提供令牌。

```sh
export ZONGZHU_RELAY_TOKEN="$(python3 -c 'import secrets; print(secrets.token_urlsafe(32))')"
export ZONGZHU_ASR_URL='https://asr.example.com/v1/audio/transcriptions'
export ZONGZHU_ASR_MODEL='your-asr-model'
export ZONGZHU_CHAT_URL='https://chat.example.com/v1/chat/completions'
export ZONGZHU_CHAT_MODEL='your-chat-model'
python3 meeting_relay.py --bind RELAY_HOST --port 8765 --data ./meeting-data
```

把 `RELAY_HOST` 换成电脑在板子同一局域网内的 IP。每个板子使用的中转地址是 `http://RELAY_HOST:8765/t/RELAY_TOKEN`，把 `RELAY_TOKEN` 换成第一次启动时生成的令牌。重启服务时沿用同一个令牌。

将服务部署在可信局域网。录音分片、转写和纪要存放在 `--data` 指定的目录，中转会保留这些文件，按需从电脑端清理。令牌、飞书 webhook 和数据目录应保存于本机。若使用云端转写或纪要服务，音频或转写会发送至所配置的服务。

## 可选的 Mac 本机处理

使用 Apple Silicon Mac、macOS 26 或更新版本，以及含 macOS 26 SDK 的 Xcode 或 Command Line Tools。首次安装会下载普通话识别资源。如果系统提示此 Mac 无法使用简体中文转写，可以通过前面的配置连接兼容转写服务。模型安装后，普通话转写和提取式纪要都可在本机运行。提取式纪要把转写里的决定、待办和时间整理为短条目。

在一个终端内编译并启动本机处理服务。

```sh
xcrun swiftc -parse-as-library -target arm64-apple-macosx26.0 \
  local/MeetingSpeech.swift -o local/meeting-speech
./local/meeting-speech --install
python3 local_provider.py --port 8766 --speech-program ./local/meeting-speech
```

在运行中转的终端，用以下四个变量替换启动示例里的地址和模型名。保留中转令牌和启动命令。

```sh
export ZONGZHU_ASR_URL='http://127.0.0.1:8766/v1/audio/transcriptions'
export ZONGZHU_ASR_MODEL='apple-speech-zh'
export ZONGZHU_CHAT_URL='http://127.0.0.1:8766/v1/chat/completions'
export ZONGZHU_CHAT_MODEL='extractive-zh'
```

## 配置设备和飞书

在支持设备用户工具的管理端，调用 `self.meeting.set_relay_url`，向 `url` 参数传入中转地址。空字符串会清除保存的地址，并恢复固件的默认设置。在没有用户工具入口时，从固件源码目录运行 `idf.py menuconfig`，在 `Xiaozhi Assistant` 中填写 `1.75C meeting relay base URL`，然后重新编译固件。设备已经保存的地址优先。

如果使用自建 Zongzhu 网关，可以在包含 `xiaozhi-esp32-server` 的源码根目录检查并应用可选的 [网关补丁](integrations/gateway-binding.patch)。重启网关后，通过 `/gateway/api/control` 发送 `action` 为 `meeting_relay` 的请求，传入 `device` 和 `value`。`value` 是中转地址。已启用口令的网关还需要登录得到的 `X-Gateway-Token`。

如果要接收飞书消息，在目标群添加自定义机器人，把完整 webhook 设置为 `ZONGZHU_FEISHU_WEBHOOK`。机器人启用签名校验时，把签名密钥设置为 `ZONGZHU_FEISHU_SECRET`。使用关键词校验时，可以设置关键词「会议纪要」。设备显示「已同步至飞书」代表飞书接口已确认这次发送。

## 试录和测试

设备在表情待机时双按电源键打开会议模式，点中心红点开始录音，长按屏幕约 1.5 秒结束。整理时可以点屏或右滑返回待机。板端等待约 90 秒，长录音可能在这之后整理完毕，结果仍可在中转电脑的数据目录与已配置的飞书群查看。

```sh
python3 -m unittest -v
```

测试创建合成 WAV 和临时数据，不需要 API 密钥、飞书机器人或语音模型。
