import io
from itertools import groupby
import json
from pathlib import Path
import tempfile
import threading
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch
import wave

from local_provider import summarize
from meeting_relay import Handler, Relay, transcription_windows


TOKEN = "local-test-token-0123456789"
SESSION = "m_0123456789abcdef"


class FakeProviders:
    def __init__(self, feishu_synced):
        self.feishu_synced = feishu_synced
        self.notifications = 0
        self.release = threading.Event()

    def transcribe(self, path):
        if not self.release.wait(3):
            raise TimeoutError("fake provider did not release")
        with wave.open(str(path), "rb") as wav:
            pcm = wav.readframes(wav.getnframes())
        return "\n".join(f"录音 {value:04d}" for value, _ in groupby(pcm[::2]))

    def summarize(self, transcript):
        return {"title": "测试会议", "summary": transcript, "todos": "写测试记录"}

    def notify(self, _):
        self.notifications += 1
        return self.feishu_synced


class RelayTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.providers = FakeProviders(feishu_synced=False)
        self.root = Path(self.temp.name)
        self.relay = Relay(self.root, self.providers)

    def tearDown(self):
        self.providers.release.set()
        self.relay.jobs.shutdown()
        self.temp.cleanup()

    def post(self, suffix, body, token=TOKEN, chunked=False):
        handler = Handler.__new__(Handler)
        handler.server = SimpleNamespace(relay=self.relay, token=TOKEN)
        handler.path = f"/t/{token}/{suffix}"
        if chunked:
            handler.headers = {"Transfer-Encoding": "chunked"}
            body = b"".join(f"{len(block):x}\r\n".encode() + block + b"\r\n"
                            for block in body) + b"0\r\n\r\n"
        else:
            if isinstance(body, str):
                body = body.encode("utf-8")
            handler.headers = {"Content-Length": str(len(body))}
        handler.rfile = io.BytesIO(body)
        replies = []
        handler.reply = lambda *args: replies.append(args)
        handler.do_POST()
        self.assertEqual(len(replies), 1)
        return replies[0]

    def finish(self, parts):
        return self.post("end_session", json.dumps({
            "cmd": "END_SESSION", "session_id": SESSION, "parts": parts,
        }))

    def upload(self, part, chunked=True):
        file = io.BytesIO()
        with wave.open(file, "wb") as wav:
            wav.setparams((1, 2, 16000, 0, "NONE", "not compressed"))
            wav.writeframes(bytes([part, 0]) * 320)
        data = file.getvalue()
        body = iter([data[:47], data[47:]]) if chunked else data
        return self.post(f"upload?session_id={SESSION}&part={part}", body, chunked=chunked)

    def test_fixed_length_upload(self):
        self.assertEqual(self.upload(1, chunked=False), (200, {"status": "accepted"}))
        self.assertEqual(self.finish(1), (202, {"status": "processing"}))

    def test_chunked_retry_background_result_and_no_false_sync(self):
        for part in (2, 2, 1):
            self.assertEqual(self.upload(part), (200, {"status": "accepted"}))
        self.assertEqual(self.finish(2), (202, {"status": "processing"}))
        self.assertEqual(self.finish(2), (202, {"status": "processing"}))
        self.providers.release.set()
        for _ in range(50):
            code, result = self.finish(2)
            if code == 200:
                break
            time.sleep(0.02)
        self.assertEqual(result["status"], "done")
        self.assertEqual(result["summary"], "录音 0001\n录音 0002")
        self.assertFalse(result["feishu_synced"])
        self.assertEqual(self.finish(2), (200, result))
        self.assertEqual(self.providers.notifications, 1)

    def test_incomplete_and_unauthorized_requests(self):
        self.assertEqual(self.finish(1)[1]["status"], "error")
        self.assertEqual(self.post("end_session", b"{}", token="wrong")[0], 404)
        self.assertEqual(self.post("upload?session_id=../x&part=1", b"x")[0], 400)
        self.assertEqual(self.providers.notifications, 0)

    def test_old_and_new_wav_boundaries_keep_samples_in_order(self):
        files = []
        for index, values in enumerate(([1, 2], [3], [4, 5, 6, 7])):
            path = self.root / f"{index}.wav"
            with wave.open(str(path), "wb") as wav:
                wav.setparams((1, 2, 16000, 0, "NONE", "not compressed"))
                wav.writeframes(b"".join(bytes([value, 0]) for value in values))
            files.append(path)
        with patch("meeting_relay.TRANSCRIPTION_FRAMES", 3):
            groups = [list(pcm[::2]) for pcm in transcription_windows(files)]
        self.assertEqual(groups, [[1, 2, 3], [4, 5, 6], [7]])


class LocalProviderTest(unittest.TestCase):
    def test_extractive_summary_preserves_assignments_and_deadlines(self):
        text = "我们决定周五发布新版。小林负责整理发布说明。小周负责周四下班前验证录音。"
        result = summarize(text)
        self.assertIn("周五发布新版", result["summary"])
        self.assertIn("小林负责整理发布说明", result["todos"])
        self.assertIn("小周负责周四下班前验证录音", result["todos"])


if __name__ == "__main__":
    unittest.main()
