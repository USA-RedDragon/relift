import base64
from pathlib import Path
import unittest
import zlib

from wasm_host_packets import video_frames, video_packets


class WasmHostPacketsTest(unittest.TestCase):
    def test_recorded_audio_and_video_stream_preserves_palette_frames(self):
        encoded = (Path(__file__).parent / 'testdata/wasm-host-channel.b64').read_bytes()
        data = zlib.decompress(base64.b64decode(encoded))
        frames = video_frames(data, 160 * 144 * 3)
        packets = video_packets(data)
        self.assertEqual(packets, [(160, 144, frame) for frame in frames])
        self.assertEqual(len(frames), 12)
        for frame in (frames[3], frames[7], frames[11]):
            self.assertEqual(len(set(zip(*[iter(frame)] * 3))), 2)
        self.assertEqual(frames[3], frames[11])
        self.assertNotEqual(frames[3], frames[7])


    def test_unknown_packet_is_rejected(self):
        with self.assertRaises(AssertionError):
            video_frames(b'X\0\0\0\0\0\0\0', 160 * 144 * 3)

    def test_truncated_audio_is_rejected(self):
        with self.assertRaises(AssertionError):
            video_frames(b'A\0\0\0\x08\0\0\0', 160 * 144 * 3)


if __name__ == '__main__':
    unittest.main()
