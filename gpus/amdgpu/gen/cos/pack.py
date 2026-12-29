import argparse
import gzip
import hashlib
import struct
from pathlib import Path

import numpy as np

p = argparse.ArgumentParser()
p.add_argument('capture', type=Path)
p.add_argument('output', type=Path)
a = p.parse_args()
rows=[]
headers=[]
packed=[]
bit_at=0
total=0
raw_count=0
n=1<<22
with gzip.open(a.capture,'rb') as f:
    for e in range(-16,-1):
        vals=np.concatenate([np.frombuffer(f.read(n*4),dtype='<u4').cumsum(dtype=np.uint32) for _ in range(2)])
        frac_bits=24 if e<-7 else 28
        stride=1<<max(0,23-e-frac_bits)
        row=vals[::stride].astype(np.int64)
        assert np.all(vals.reshape(-1,stride)==row[:,None])
        size=min(len(row),1024)
        indices=np.arange(size,dtype=np.int64)
        rows.append((len(headers),size.bit_length()-1,stride.bit_length()-1))
        for yy in row.reshape(-1,size):
            change=yy[-1]-yy[0]
            slope=change*size//(size-1)
            predictor=indices*slope//size + yy[0]
            delta=yy-predictor
            low=int(delta.min())
            residual=delta-low
            width=int(residual.max()).bit_length()
            start=int(yy[0])+low
            assert bit_at < 1<<27
            if width>24 or abs(slope)*(size-1)>2147483647 or abs(low)>127:
                headers.append((0,0,(31<<27)|bit_at))
                packed.append(yy.astype('<u4'))
                bit_at+=size*32
                raw_count+=1
            else:
                headers.append((start&0xffffffff,int(slope)&0xffffffff,(width<<27)|bit_at))
                if width:
                    offsets=indices*width
                    shifts=offsets&31
                    k=offsets>>5
                    words=np.zeros(size*width//32+1,dtype='<u4')
                    np.bitwise_or.at(words,k,(residual<<shifts).astype('<u4'))
                    cross=shifts+width>32
                    np.bitwise_or.at(words,k[cross]+1,(residual[cross]>>(32-shifts[cross])).astype('<u4'))
                    readback=(words[k].astype(np.uint64)|(words[k+1].astype(np.uint64)<<32))>>shifts.astype(np.uint64)
                    assert np.array_equal((readback&((1<<width)-1)).astype(np.int64)+predictor+low,yy)
                    assert words[-1]==0
                    packed.append(words[:-1])
                    bit_at+=size*width
                else:
                    assert np.array_equal(predictor+low,yy)
        total+=len(row)
    assert not f.read(1)
with a.output.open('wb') as f:
    f.write(struct.pack('<3I',len(rows),len(headers),bit_at//32))
    np.asarray(rows,dtype='<u4').tofile(f)
    np.asarray(headers,dtype='<u4').tofile(f)
    for chunk in packed:
        chunk.tofile(f)
    f.write(struct.pack('<I',0))
print('entries',total,'headers',len(headers),'raw',raw_count,'packed_words',bit_at//32,'bytes',a.output.stat().st_size)
print('sha256',hashlib.file_digest(a.output.open('rb'),'sha256').hexdigest())
