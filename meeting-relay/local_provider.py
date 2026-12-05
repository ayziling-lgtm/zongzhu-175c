#!/usr/bin/env python3
"""Loopback provider for on-device Mandarin transcription and extractive minutes."""

import argparse
from collections import Counter
from difflib import SequenceMatcher
from email import policy
from email.parser import BytesParser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import json
from pathlib import Path
import re
import subprocess
import tempfile
import wave


ACTION = re.compile(r"负责|跟进|提交|准备|分配|处理|安排|落实|完成|交付|更新|检查|确认|需要|请.{1,12}(?:检查|确认|提交)")
DECISION = re.compile(r"决定|确定|达成|同意|采用|结论|通过|推迟|取消|目标|计划|发布")
DEADLINE = re.compile(r"今天|明天|下周|周[一二三四五六日天]|月底|本月底|上午|下午|之前|下班前|\d+[月日:：]")
FILLER = re.compile(r"^(?:嗯+|啊+|好+|谢谢(?:大家)?|我听不到|这里是会议录音测试)$")
MIC_CHECK = re.compile(r"(?:这里|现在)是(?:会议)?录音测试")
CLAUSE = re.compile(
    r"(?<!^)(?=小[\u3400-\u9fff]{1,2}(?:负责|跟进|提交|准备|确认)"
    r"|(?:我们|大家)(?:一致)?(?:决定|确定|同意))"
    r"|[，,]\s*(?=(?:我们|大家)(?:一致)?(?:决定|确定|同意))"
)
NUMERALS = str.maketrans("０１２３４５６７８９零一二三四五六七八九", "01234567890123456789")
DETAILS = re.compile(r"周[1-7日天]|\d{1,2}[月日点时分]|小[\u3400-\u9fff]{1,2}(?=负责|跟进|提交|准备|确认)")


def normalized(text):
    compact = re.sub(r"[^\w]", "", text, flags=re.UNICODE)
    return compact.translate(NUMERALS).casefold()


def similar(text, selected):
    value = normalized(text)
    details = DETAILS.findall(value)
    return any(
        details == DETAILS.findall(previous)
        and SequenceMatcher(None, value, previous, autojunk=False).ratio() >= 0.86
        for previous in selected
    )


def summarize(transcript):
    sentences = []
    transcript = CLAUSE.sub("。", MIC_CHECK.sub("。", transcript))
    for line in re.split(r"[。！？!?\n]+", transcript):
        line = line.strip(" \r\t，,；;。！？")
        if len(line) > 180:
            sentences.extend(part.strip() for part in re.split(r"[，,；;]", line) if part.strip())
        elif line:
            sentences.append(line)
    sentences = list(dict.fromkeys(s for s in sentences if len(s) >= 4 and not FILLER.fullmatch(s)))
    if not sentences:
        raise ValueError("没有识别到可整理的会议内容")

    words = [set(re.findall(r"[A-Za-z0-9]{2,}|[\u3400-\u9fff]{2}", text.casefold()))
             for text in sentences]
    frequencies = Counter(term for row in words for term in row)

    def rank(index):
        text = sentences[index]
        topic = sum(min(frequencies[term] - 1, 3) for term in words[index])
        return (
            5 * bool(DECISION.search(text))
            + 3 * bool(ACTION.search(text))
            + 2 * bool(DEADLINE.search(text))
            + min(len(text), 55) / 55
            + min(topic, 12) / 12
        )

    ordered = sorted(range(len(sentences)), key=rank, reverse=True)
    selected = []
    selected_text = []
    length = 0
    for index in ordered:
        text = sentences[index][:180]
        if length + len(text) <= 970 and not similar(text, selected_text):
            selected.append(index)
            selected_text.append(normalized(text))
            length += len(text)
        if len(selected) == 8:
            break
    topic = next((line for line in sentences if DECISION.search(line)), sentences[selected[0]])
    topic = re.sub(r"^(?:这次会议|会议|我们)(?:一致)?(?:决定|确定|同意)?[：:，, ]*", "", topic)
    title = (topic.strip()[:26] or "会议纪要")
    tasks = []
    task_text = []
    for line in sentences:
        task = line[:120]
        if ACTION.search(task) and not similar(task, task_text):
            tasks.append(task)
            task_text.append(normalized(task))
        if len(tasks) == 4:
            break
    return {
        "title": title,
        "summary": "\n".join("• " + sentences[i][:180] for i in sorted(selected)),
        "todos": "\n".join("• " + line for line in tasks[:4]),
    }


def transcribe(body, content_type, program):
    if not program.is_file():
        raise RuntimeError("Mandarin speech program is unavailable")
    header = f"Content-Type: {content_type}\r\nMIME-Version: 1.0\r\n\r\n".encode("ascii")
    message = BytesParser(policy=policy.default).parsebytes(header + body)
    if not message.is_multipart():
        raise ValueError("Expected a multipart WAV request")
    files = [part for part in message.iter_parts()
             if part.get_param("name", header="content-disposition") == "file"]
    if len(files) != 1:
        raise ValueError("Expected a single WAV file")
    wav = files[0].get_payload(decode=True)
    with wave.open(io.BytesIO(wav), "rb") as audio:
        if (audio.getnchannels(), audio.getsampwidth(), audio.getframerate()) != (1, 2, 16000):
            raise ValueError("Expected 16 kHz, 16-bit, mono PCM")
        if not 0 < audio.getnframes() <= 480_000:
            raise ValueError("Audio length outside the transcription window")
    with tempfile.TemporaryDirectory(prefix="zongzhu-speech-") as temporary:
        path = Path(temporary) / "recording.wav"
        path.write_bytes(wav)
        result = subprocess.run([str(program), str(path)], check=True, capture_output=True,
                                text=True, timeout=28)
    return {"text": result.stdout.strip()}


class Handler(BaseHTTPRequestHandler):
    def setup(self):
        super().setup()
        self.connection.settimeout(20)

    def do_POST(self):
        try:
            if self.path not in ("/v1/chat/completions", "/v1/audio/transcriptions"):
                self.send_error(404)
                return
            length = int(self.headers.get("Content-Length", "0"))
            if not 0 < length <= 1_020_000:
                raise ValueError("Invalid payload size")
            body = self.rfile.read(length)
            if len(body) != length:
                raise ValueError("Incomplete request body")
            if self.path == "/v1/audio/transcriptions":
                if self.server.speech_program is None:
                    self.send_error(503)
                    return
                value = transcribe(body, self.headers["Content-Type"], self.server.speech_program)
            else:
                request = json.loads(body)
                transcript = next(message["content"] for message in reversed(request["messages"])
                                  if message["role"] == "user")
                if not isinstance(transcript, str):
                    raise ValueError("Invalid transcript")
                content = json.dumps(summarize(transcript), ensure_ascii=False)
                value = {"choices": [{"message": {"content": content}}]}
        except (KeyError, StopIteration, TypeError, ValueError, EOFError, wave.Error):
            self.send_error(400)
            return
        except (OSError, RuntimeError, subprocess.SubprocessError) as error:
            print(f"Local provider: {type(error).__name__}", flush=True)
            self.send_error(503)
            return
        response = json.dumps(value, ensure_ascii=False).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(response)))
        self.end_headers()
        self.wfile.write(response)

    def log_message(self, *_):
        pass


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--port", type=int, default=8769)
    parser.add_argument("--speech-program", type=Path)
    settings = parser.parse_args()
    if settings.speech_program is not None:
        settings.speech_program = settings.speech_program.resolve()
        if not settings.speech_program.is_file():
            parser.error("--speech-program must point to a built meeting-speech program")
    with ThreadingHTTPServer(("127.0.0.1", settings.port), Handler) as server:
        server.speech_program = settings.speech_program
        print(f"Local meeting processing is listening on 127.0.0.1:{settings.port}", flush=True)
        server.serve_forever()
