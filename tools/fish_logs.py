"""Read fish diagnostics over UDP without changing its control mode."""
import argparse
from datetime import datetime, timezone
from pathlib import Path
import threading
import time
from deck_server import exchange, robot_address


def read_page(ip,port,cursor,transport=exchange):
    reply=transport(ip,port,f'logs {cursor}',timeout=2)
    header,_,body=reply.partition('\n')
    if not header.startswith('logs '): raise ValueError('Fish needs diagnostic firmware before logs can be read')
    fields=dict(p.split('=',1) for p in header.split() if '=' in p)
    next_cursor=int(fields['next']); newest=int(fields['newest'])
    if next_cursor<0 or next_cursor>newest: raise ValueError('Invalid diagnostic cursor')
    return fields,body,next_cursor


def collect(ip,port,path,seconds=30,cancel=None,progress=lambda _:None,transport=exchange):
    ip=robot_address(ip); path=Path(path); path.parent.mkdir(parents=True,exist_ok=True)
    cancel=cancel or threading.Event(); cursor=0; boot=None; received=False
    deadline=time.monotonic()+seconds
    with path.open('w',encoding='utf-8') as out:
        out.write(f'Fish {ip}:{port} · {datetime.now(timezone.utc).isoformat()}\n')
        while not cancel.is_set():
            try:
                summary=transport(ip,port,'diag',timeout=2)
                if not summary.startswith('diag '): raise ValueError('Fish needs diagnostic firmware before logs can be read')
                out.write(summary+'\n'); received=True
                for _ in range(8):
                    fields,body,next_cursor=read_page(ip,port,cursor,transport)
                    # A power cycle can discard RTC history and restart sequence numbers.
                    if boot and boot!=fields['boot'] and next_cursor<cursor:
                        cursor=0; boot=fields['boot']; continue
                    boot=fields['boot']; cursor=next_cursor
                    if fields.get('lost')=='1': out.write('[older events overwritten]\n')
                    out.write(body)
                    if fields.get('more')!='1': break
            except OSError as error:
                out.write(f'[UDP unavailable: {error}]\n')
            out.flush()
            remaining=deadline-time.monotonic()
            if remaining<=0: break
            progress(f'Recording fish logs · {int(remaining)}s')
            cancel.wait(min(2,remaining))
    if not received: raise ValueError(f'Fish did not reply; connection log saved to {path}')
    return str(path)


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('ip'); parser.add_argument('--port',type=int,default=4210)
    parser.add_argument('--seconds',type=int,default=60)
    parser.add_argument('--output',default='fish-diagnostics.local.log')
    args=parser.parse_args()
    print(collect(args.ip,args.port,args.output,max(0,args.seconds),progress=print))
