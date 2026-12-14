import json, math, ipaddress
STATES=set('STANDBY PREHEATING CHARGING ROASTING PAUSED COOLDOWN EMERGENCY'.split())
EVENTS=set('standby precalentamiento carga_grano inicio_tostion pausa enfriamiento emergencia falla_termocupla sd_error'.split())
U=4294967295
EXTRA='paso temp_obj_c temp_precal_c t_rest_s t_enfr_s pot_est_w energia_est_wh ptc_activo emergencia alarmas pwm_raw hx_ok ina_ok rtc_ok rtc_osf temp_rtc_c oled_ok wifi_ok wifi_ip mqtt_ok sd_ok perfiles sd puback pila_b'.split()
BASE='temp_c tc_ok peso_g estado modo pwm_ptc pwm_blw pwm_mtr volt_v corr_a pot_w t_trans_s t_cfg_s'.split()
def require(ok,k):
 if not ok: raise ValueError('campo inválido: '+k)
def val(d,k):
 require(k in d,k); return d[k]
def num(d,k,lo=0,hi=U,integer=False,nullable=False):
 x=val(d,k)
 if x is None and nullable:return
 require(type(x) in ((int,) if integer else (int,float)) and lo<=x<=hi,k)
def boolean(d,k,nullable=False):
 x=val(d,k);require(type(x) is bool or (nullable and x is None),k)
def text(d,k,allowed=None):
 x=val(d,k);require(isinstance(x,str) and 0<len(x)<=32 and (allowed is None or x in allowed),k)
def common(d,dev):
 require(isinstance(d,dict),'JSON');num(d,'ver',1,2,True);v=d['ver'];text(d,'device_id');require(d['device_id']==dev,'device_id');num(d,'seq',1 if v==2 else 0,U if v==2 else 2**31-1,True);num(d,'ts',0,2**63-1 if v==2 else 4102444800,True);text(d,'ts_fuente',{'rtc','sntp','none'})
 if v==2:
  require((d['ts']==0 and d['ts_fuente']=='none') or (d['ts']>=1704067200 and d['ts_fuente']!='none'),'ts');boolean(d,'tc_ok');num(d,'temp_c',.25,1023.75,nullable=True);require(d['tc_ok']==(d['temp_c'] is not None),'tc_ok/temp_c')
  if d['temp_c'] is not None:require(d['temp_c']*4%1==0,'temp_c resolución')
 else:num(d,'temp_c',-50,600)
 return v
def validar_evento(d,dev):
 v=common(d,dev);text(d,'evento',EVENTS if v==2 else None);text(d,'estado',STATES|{'TC_ERROR','SD_ERROR'} if v==2 else None)
def validar_telemetria(d,dev):
 v=common(d,dev);boolean(d,'tc_ok');text(d,'estado',STATES)
 for k,lo,hi in [('peso_g',-2380 if v==2 else -1000,2380 if v==2 else 50000),('volt_v',0 if v==2 else -100,36 if v==2 else 100),('corr_a',0 if v==2 else -200,8.192 if v==2 else 200),('pot_w',0 if v==2 else -10000,294.9 if v==2 else 10000)]:num(d,k,lo,hi,nullable=v==2)
 for k,lo,hi in [('modo',0,3),('pwm_ptc',0,100),('pwm_blw',0,100),('pwm_mtr',0,100),('t_trans_s',0,U if v==2 else 86400),('t_cfg_s',30 if v==2 else 0,3600 if v==2 else 86400)]:num(d,k,lo,hi,True)
 if v==1:return
 for k,lo,hi in [('paso',0,3),('t_rest_s',0,3600),('alarmas',0,31)]:num(d,k,lo,hi,True)
 num(d,'t_enfr_s',0,60,True,True)
 for k,lo,hi in [('temp_obj_c',80,224),('temp_precal_c',80,220),('pot_est_w',0,100.62),('energia_est_wh',0,float('inf')),('temp_rtc_c',-40,85)]:
  num(d,k,lo,hi,nullable=k=='temp_rtc_c');require(d[k] is None or math.isfinite(d[k]),k)
 for k in 'ptc_activo emergencia hx_ok ina_ok rtc_ok oled_ok wifi_ok mqtt_ok sd_ok'.split():boolean(d,k)
 boolean(d,'rtc_osf',True)
 require(d['hx_ok']==(d['peso_g'] is not None),'hx_ok');require(all((d[k] is not None)==d['ina_ok'] for k in ['volt_v','corr_a','pot_w']),'ina_ok')
 ip=val(d,'wifi_ip')
 if ip is not None:
  require(isinstance(ip,str),'wifi_ip');ipaddress.IPv4Address(ip)
 def arr(k,n,hi,nullable=False):
  x=val(d,k)
  if x is None and nullable:return
  require(isinstance(x,list) and len(x)==n and all(type(y) is int and 0<=y<=hi for y in x),k)
 arr('pwm_raw',3,255);arr('pila_b',9,U,True)
 p=val(d,'perfiles');require(isinstance(p,list) and len(p)==4,'perfiles')
 for row in p:
  require(isinstance(row,list) and len(row)==5,'perfil');num({'x':row[0]},'x',80,224);num({'x':row[1]},'x',30,3600,True)
  for x in row[2:]:num({'x':x},'x',0,100,True)
 for k in ('sd','puback'):
  obj=val(d,k)
  if obj is None:continue
  require(isinstance(obj,dict),k)
  if k=='sd':
   for x in ('disponible','llena'):boolean(obj,x)
   num(obj,'libre_pct',0,100,True,True);num(obj,'ram',0,64,True)
   for x in 'escrituras prom_us max_us ack_seq descartes remontajes'.split():num(obj,x,0,U,True)
  else:
   for x in 'tx_ms muestra_ms prom_ms max_ms'.split():num(obj,x,0,U,True,x=='muestra_ms')
def guardar(con,dev,d,ahora,tocar,payload,table,fields):
 row={'device_id':dev,'seq':d['seq'],'ts_origen':d['ts'],'ts_fuente':d['ts_fuente'],'ts_recepcion':ahora,'ver':d['ver'],'payload_json':payload.decode('utf-8')}
 for k in fields:
  x=d.get(k);row[k]=json.dumps(x,separators=(',',':'),ensure_ascii=False) if isinstance(x,(dict,list)) else x
 with con:
  # Shared sequence across both classes. Existing historical records are preserved.
  other='eventos' if table=='telemetria' else 'telemetria'
  if con.execute(f'SELECT 1 FROM {other} WHERE device_id=? AND seq=?',(dev,d['seq'])).fetchone():return False
  cur=con.execute(f'INSERT INTO {table} ({",".join(row)}) VALUES ({",".join("?" for _ in row)}) ON CONFLICT(device_id,seq) DO NOTHING',tuple(row.values()))
  tocar(con,dev,ahora,seq=d['seq']);return cur.rowcount==1
def guardar_telemetria(con,dev,d,ahora,tocar,payload):return guardar(con,dev,d,ahora,tocar,payload,'telemetria',BASE+EXTRA)
def guardar_evento(con,dev,d,ahora,tocar,payload):return guardar(con,dev,d,ahora,tocar,payload,'eventos',['evento','estado','temp_c','tc_ok'])


# Extension ambiental compatible con MQTT v2 anterior.
AMBIENTALES = [
    "temp_amb_c",
    "presion_hpa",
    "humedad_pct"
]

EXTRA += AMBIENTALES

_validar_telemetria_anterior = validar_telemetria

def validar_telemetria(d, dev):
    _validar_telemetria_anterior(d, dev)

    if d["ver"] != 2:
        return

    for campo, minimo, maximo in [
        ("temp_amb_c", -40, 85),
        ("presion_hpa", 300, 1100),
        ("humedad_pct", 0, 100)
    ]:
        if campo in d:
            num(d, campo, minimo, maximo, nullable=True)
