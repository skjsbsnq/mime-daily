#!/usr/bin/env python3
"""Compile the real post-handshake state transition with transport helpers stubbed."""
import argparse,pathlib,subprocess
root=pathlib.Path(__file__).resolve().parents[2]
p=argparse.ArgumentParser();p.add_argument('--output',type=pathlib.Path,required=True);a=p.parse_args();a.output.mkdir(parents=True,exist_ok=True)
source=(root/'guest/secur32/tls.c').read_text();start=source.index('SECURITY_STATUS TlsPostHandshake(');opening=source.index('{',start);depth=1;i=opening+1
while depth:
 if source[i]=='{':depth+=1
 elif source[i]=='}':depth-=1
 i+=1
(a.output/'tls-post-handshake-body.inc').write_text(source[start:i])
exe=a.output/'tls-post-handshake'
subprocess.run(['clang','-std=c23','-g','-O1','-fsanitize=address,undefined','-fno-omit-frame-pointer','-I',str(a.output),str(root/'tests/compat/tls-post-handshake.c'),'-o',str(exe)],check=True)
raise SystemExit(subprocess.run([str(exe)]).returncode)
