"""Local integration fixtures. No network, camera, sound card or copyrighted clips."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest

PLAYER = str(Path(sys.argv.pop(1)).resolve())
FFMPEG = str(Path(sys.argv.pop(1)).resolve())


class PlayerTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temp.cleanup)
        cls.root = Path(temp.name)
        color = ["-f", "lavfi", "-i", "testsrc2=size=160x90:rate=20:duration=1.2"]
        silence = ["-f", "lavfi", "-i", "anullsrc=r=44100:cl=mono:d=1.2"]
        delayed = color + ["-itsoffset", "0.9"] + silence
        for name, sources in [("both", color + silence), ("video", color),
                              ("audio", silence), ("delayed", delayed)]:
            subprocess.run([FFMPEG, "-nostdin", "-loglevel", "error", *sources,
                            "-c:v", "ffv1", "-c:a", "pcm_s16le", str(cls.root / (name + ".mkv"))],
                           check=True, timeout=15)
        (cls.root / "broken.mkv").write_bytes(b"invalid fixture")

    def play(self, name, *args, ok=True):
        proc = subprocess.run([PLAYER, "--headless", *args, str(self.root / (name + ".mkv"))],
                              capture_output=True, timeout=12, text=True, errors="replace")
        if not ok:
            self.assertEqual(proc.returncode, 1, proc.stderr)
            return
        self.assertEqual(proc.returncode, 0, proc.stderr)
        return {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", proc.stdout)}

    def test_audio_and_video(self):
        s = self.play("both")
        self.assertEqual((s["decoded"], s["shown"]), (24, 24))
        self.assertTrue(57500 <= s["samples"] <= 57700, s)
        self.assertTrue(1 <= s["queue_peak"] <= 12, s)
        self.assertGreaterEqual(s["elapsed_ms"], 850)

    def test_video_without_audio(self):
        s = self.play("video")
        self.assertEqual((s["shown"], s["samples"]), (24, 0))
        self.assertGreaterEqual(s["elapsed_ms"], 1050)

    def test_audio_without_video(self):
        s = self.play("audio")
        self.assertEqual(s["shown"], 0)
        self.assertTrue(57500 <= s["samples"] <= 57700, s)

    def test_delayed_audio_track(self):
        # 900 ms 等于 18 帧，超过 12 帧缓存。音轨应在 2.1 秒附近结束，
        # 不能在首次解码到它时立即起播，也不应补入已播放的前导静音。
        s = self.play("delayed")
        self.assertEqual((s["decoded"], s["shown"]), (24, 24))
        self.assertTrue(57500 <= s["samples"] <= 57700, s)
        self.assertGreaterEqual(s["elapsed_ms"], 1800)

    def test_pause_resume_and_seek(self):
        s = self.play("both", "--exercise-controls")
        self.assertEqual((s["pauses"], s["seeks"]), (1, 1))
        self.assertTrue(1 <= s["shown"] < 24, s)
        self.assertGreaterEqual(s["elapsed_ms"], 360)

    def test_corrupt_container(self):
        self.play("broken", ok=False)

    def test_missing_file(self):
        self.play("missing", ok=False)


if __name__ == "__main__":
    unittest.main(verbosity=2)

