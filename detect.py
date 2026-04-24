

import sys, os, cv2, time, json
import numpy as np
import paho.mqtt.client as mqtt

CAM_ID    = os.environ.get("CAM_ID", sys.argv[1] if len(sys.argv) > 1 else "cam1")
ONNX_PATH = os.environ.get("ONNX_PATH", "/home/pi/firehub-ai/best_320.onnx")
RTSP_URL  = f"rtsp://127.0.0.1:8554/{CAM_ID}"

IMGSZ=320; SWAP_RB=True
FPS_INFER=3; CONF_TH=0.30; FIRE_ALARM_TH=0.38; DRAW_CONF_TH=0.38
PERSIST_FRAMES=2; IOU_TH=0.50; TOPK_PRE=15; MAX_DETS=5
MIN_AREA_RATIO=0.003; MIN_BOX_SIDE=8
FLUSH_FRAMES=8; RECONNECT_WARMUP=20; READ_TIMEOUT_SEC=1.0
MQTT_HOST="127.0.0.1"; MQTT_PORT=1883; MQTT_USER="backend"; MQTT_PASS="raspberry"
PRINT_EVERY=10; NAMES={0:"fire"}

def connect_mqtt():
    c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2, client_id=f"firehub-ai-{CAM_ID}")
    c.username_pw_set(MQTT_USER, MQTT_PASS)
    c.connect(MQTT_HOST, MQTT_PORT, keepalive=60)
    c.loop_start()
    print(f"[MQTT] conectado cams/{CAM_ID}/ai")
    return c

def letterbox(im, s):
    h,w=im.shape[:2]; r=min(s/h,s/w)
    nh,nw=int(round(h*r)),int(round(w*r))
    c=np.full((s,s,3),114,dtype=np.uint8)
    t=(s-nh)//2; l=(s-nw)//2
    c[t:t+nh,l:l+nw]=cv2.resize(im,(nw,nh),interpolation=cv2.INTER_LINEAR)
    return c,r,t,l

def nms_xyxy(boxes,scores,iou_th=0.5):
    idxs=scores.argsort()[::-1]; keep=[]
    while idxs.size>0:
        i=idxs[0]; keep.append(i)
        if idxs.size==1: break
        xx1=np.maximum(boxes[i,0],boxes[idxs[1:],0]); yy1=np.maximum(boxes[i,1],boxes[idxs[1:],1])
        xx2=np.minimum(boxes[i,2],boxes[idxs[1:],2]); yy2=np.minimum(boxes[i,3],boxes[idxs[1:],3])
        inter=np.maximum(0,xx2-xx1)*np.maximum(0,yy2-yy1)
        a=(boxes[i,2]-boxes[i,0])*(boxes[i,3]-boxes[i,1])
        b=(boxes[idxs[1:],2]-boxes[idxs[1:],0])*(boxes[idxs[1:],3]-boxes[idxs[1:],1])
        iou=inter/(a+b-inter+1e-9); idxs=idxs[1:][iou<iou_th]
    return keep

def open_cap(url):
    cap=cv2.VideoCapture(url,cv2.CAP_FFMPEG); cap.set(cv2.CAP_PROP_BUFFERSIZE,1); return cap

def grab_latest(cap,flush=10,timeout_sec=3.0):
    t0=time.time(); ok_any=False
    for _ in range(flush):
        if (time.time()-t0)>timeout_sec: break
        ok=cap.grab()
        if ok: ok_any=True
        else: break
    if not ok_any: return False,None
    ok,frame=cap.retrieve(); return ok,frame

def warmup(cap,n=20):
    for _ in range(n):
        if not cap.grab(): break

cv2.setNumThreads(4)          
net = cv2.dnn.readNetFromONNX(ONNX_PATH)
net.setPreferableBackend(cv2.dnn.DNN_BACKEND_OPENCV)
net.setPreferableTarget(cv2.dnn.DNN_TARGET_CPU)


cap=open_cap(RTSP_URL)
ok,frame0=grab_latest(cap,flush=RECONNECT_WARMUP,timeout_sec=READ_TIMEOUT_SEC)
if not ok: raise RuntimeError("[RTSP] no se pudo leer el primer frame")
H,W=frame0.shape[:2]; min_area=MIN_AREA_RATIO*W*H
print(f"[RTSP] frame OK  {W}x{H}  min_area={min_area:.1f}px2")

try: mqttc=connect_mqtt()
except Exception as e: print(f"[MQTT] ERROR: {e}"); mqttc=None

last_infer=0.0; infer_count=0; hit=0; t_last_log=time.time()

while True:
    ok,frame=grab_latest(cap,flush=FLUSH_FRAMES,timeout_sec=READ_TIMEOUT_SEC)
    if not ok:
        time.sleep(0.3); cap.release(); cap=open_cap(RTSP_URL); warmup(cap,RECONNECT_WARMUP); continue

    now=time.time()
    if now-last_infer<(1.0/FPS_INFER): continue
    last_infer=now; infer_count+=1

    img,r,top,left=letterbox(frame,IMGSZ)
    blob=cv2.dnn.blobFromImage(img,1/255.0,(IMGSZ,IMGSZ),swapRB=SWAP_RB,crop=False)
    net.setInput(blob)
    t_inf0=time.time(); raw=net.forward(); t_inf1=time.time()

    preds=np.squeeze(raw).T
    cx,cy,pw,ph=preds[:,0],preds[:,1],preds[:,2],preds[:,3]
    conf=preds[:,4].astype(np.float32)
    cls=np.zeros(len(conf),dtype=np.int32)

    mask=conf>=CONF_TH
    cx,cy,pw,ph,conf,cls=cx[mask],cy[mask],pw[mask],ph[mask],conf[mask],cls[mask]
    if conf.size>TOPK_PRE:
        idx=np.argsort(conf)[-TOPK_PRE:]
        cx,cy,pw,ph,conf,cls=cx[idx],cy[idx],pw[idx],ph[idx],conf[idx],cls[idx]

    detections=[]; fire_best=0.0
    if conf.size>0:
        x1=(cx-pw/2-left)/r; y1=(cy-ph/2-top)/r
        x2=(cx+pw/2-left)/r; y2=(cy+ph/2-top)/r
        x1=np.clip(x1,0,W-1); x2=np.clip(x2,0,W-1)
        y1=np.clip(y1,0,H-1); y2=np.clip(y2,0,H-1)
        boxes=np.stack([x1,y1,x2,y2],axis=1)
        bw,bh=(x2-x1),(y2-y1)
        ok_s=(bw*bh>min_area)&(bw>=MIN_BOX_SIDE)&(bh>=MIN_BOX_SIDE)
        boxes,conf,cls=boxes[ok_s],conf[ok_s],cls[ok_s]
        if conf.size>0:
            kept=nms_xyxy(boxes,conf,IOU_TH)
            kept=sorted(kept,key=lambda i:conf[i],reverse=True)[:MAX_DETS]
            for i in kept:
                bx=boxes[i]; c=float(conf[i]); lb=NAMES.get(int(cls[i]),str(cls[i]))
                if c>=DRAW_CONF_TH:
                    detections.append({"label":lb,"conf":round(c,4),
                        "bbox":[round(float(bx[0]),1),round(float(bx[1]),1),
                                round(float(bx[2]),1),round(float(bx[3]),1)]})
                if lb=="fire" and c>fire_best: fire_best=c

    alarm_now=fire_best>=FIRE_ALARM_TH
    hit=(hit+1) if alarm_now else max(0,hit-3)
    alarm=hit>=PERSIST_FRAMES

    if infer_count%PRINT_EVERY==0:
        fps_real=PRINT_EVERY/max(1e-9,time.time()-t_last_log)
        t_last_log=time.time()
        print(f"[{CAM_ID}] alarm={alarm} best={fire_best:.3f} hit={hit} "
              f"det={len(detections)} fps={fps_real:.1f} inf={(t_inf1-t_inf0)*1000:.0f}ms")

    payload={"ts":int(time.time()*1000),"alarm":bool(alarm),"hit_count":int(hit),
             "best_conf":round(fire_best,4),"detections":detections,
             "w":int(W),"h":int(H),"infer_ms":round((t_inf1-t_inf0)*1000,1),"cam_id":CAM_ID}
    if mqttc:
        try: mqttc.publish(f"cams/{CAM_ID}/ai",json.dumps(payload),qos=0,retain=False)
        except Exception as e: print(f"[MQTT] error: {e}")
