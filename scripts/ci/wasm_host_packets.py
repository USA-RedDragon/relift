def video_packets(data):
    frames, pos = [], 0
    while pos < len(data):
        assert len(data) - pos >= 8
        kind, n = data[pos:pos + 1], int.from_bytes(data[pos + 4:pos + 8], 'little')
        assert pos + 8 + n <= len(data), (kind, n)
        if kind == b'A':
            assert n >= 8, (kind, n)
            rate = int.from_bytes(data[pos + 8:pos + 12], 'little')
            channels = int.from_bytes(data[pos + 12:pos + 14], 'little')
            assert rate and 0 < channels <= 8, (rate, channels)
        else:
            assert kind == b'V' and n >= 4, (kind, n)
            width = int.from_bytes(data[pos + 8:pos + 10], 'little')
            height = int.from_bytes(data[pos + 10:pos + 12], 'little')
            frames.append((width, height, data[pos + 12:pos + 8 + n]))
        pos += 8 + n
    return frames


def video_frames(data, size):
    frames = video_packets(data)
    for width, height, rgb in frames:
        assert (width, height, len(rgb)) == (160, 144, size)
    return [rgb for _, _, rgb in frames]
