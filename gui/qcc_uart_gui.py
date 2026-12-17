from __future__ import annotations
import sys, time, datetime, os
from pathlib import Path
from dataclasses import dataclass, field
sys.path.insert(0,str(Path(__file__).with_name("vendor")))
# BlueSuite may set TCL_LIBRARY globally; use the Tcl bundled with this Python.
tcl_root=Path(sys.base_prefix)/"tcl"
for env,pattern,entry in (("TCL_LIBRARY","tcl*","init.tcl"),("TK_LIBRARY","tk*","tk.tcl")):
    for folder in tcl_root.glob(pattern):
        if (folder/entry).is_file():
            os.environ[env]=str(folder);break
import tkinter as tk
from tkinter import ttk, messagebox, filedialog
try:
    import serial
    from serial.tools import list_ports
except ImportError:
    serial=None
    list_ports=None

CODEC={1:"SBC",2:"MP3",3:"AAC",4:"FastStream",5:"aptX",6:"aptX Sprint",7:"aptX HD",8:"aptX LL"}
def number(s):
    try:return int(s)
    except (ValueError,TypeError):return None
def duration(s):
    if s is None:return "--:--"
    seconds=s//1000
    return f"{seconds//60}:{seconds%60:02}"
def decode(raw,charset):
    encoding={106:"utf-8",1013:"utf-16-be",1014:"utf-16-le",4:"latin-1"}.get(charset,"utf-8")
    return bytes(raw).decode(encoding,errors="replace").rstrip("\x00")
def hexbytes(s):
    return b"" if s=="-" else bytes.fromhex(s)

@dataclass
class Link:
    connected: bool=False
    status: str="UNKNOWN"
    position: int|None=None
    length: int|None=None
    metadata: dict=field(default_factory=dict)
    fragments: dict=field(default_factory=dict)
    mac: str=""
    meta_result: str=""
class Model:
    def __init__(self):
        self.version=0; self.links=[Link(),Link()]; self.active=None; self.state="?"; self.calls=("65535","65535")
        self.pdl={}; self.browse=[]; self.browse_status=""; self.codec="—"; self.volume=None
        self.last_cfm=""; self.capabilities=set()
    def feed(self,line):
        tag=None
        parts=line.strip().split()
        if len(parts)>=3 and parts[0]=="RSP":
            tag=number(parts[1]); parts=parts[2:]
        if not parts:return tag,parts
        p=parts
        if p[0] in ("READY","VERSION"):
            for v in p:
                if v.startswith("UART/"):self.version=number(v.split("/")[-1]) or 0
        elif p[0]=="CAPS":self.capabilities=set(p[1:])
        elif p[0]=="DEVICE" and len(p)>=4:self.active=number(p[1])
        elif p[0]=="LINK" and len(p)>=3:
            i=number(p[1])
            if i in (0,1):self.links[i].mac=p[2]
        elif p[0]=="STATUS" and len(p)>=3 and self.active in (0,1):
            self.links[self.active].status=p[2]
        elif p[0]=="TIME" and len(p)>=4 and self.active in (0,1):
            l=self.links[self.active]; l.position=number(p[2]);l.length=number(p[3])
        elif p[0]=="VOL" and len(p)>1:self.volume=number(p[1])
        elif p[0]=="STATE" and len(p)>1:self.state=p[1]
        elif p[0]=="CALLSTATE" and len(p)>=3:self.calls=(p[1],p[2])
        elif p[0]=="CODEC" and len(p)>=4:
            self.codec=f"{CODEC.get(number(p[1]),p[1])} · {p[2]} Hz · mode {p[3]}"
        elif p[0]=="PDL" and len(p)>=5 and p[1]!="END":
            idx=number(p[1]); mac=p[2]
            old=self.pdl.get(idx,{})
            self.pdl[idx]={"mac":mac,"profiles":p[3],"connected":p[4]=="1","name":old.get("name","") if old.get("mac")==mac else ""}
        elif p[0]=="EVT" and len(p)>=3:
            kind=p[1];i=number(p[2])
            if kind=="ACTIVE":self.active=i if i in (0,1) else None
            elif kind=="STATE":self.state=p[2]
            elif kind=="CALLSTATE" and len(p)>=4:self.calls=(p[2],p[3])
            elif kind=="NAME" and len(p)>=5:
                for d in self.pdl.values():
                    if d["mac"]==p[2]:d["name"]=decode(hexbytes(p[4]),106) if p[3]=="0" else "Недоступно"
            elif kind=="CFM" and len(p)>=5:self.last_cfm=f"Link {p[2]} · type {p[3]} · status {p[4]}"
            elif kind=="ACK" and len(p)>=6:self.last_cfm=f"Link {p[2]} · ID {p[3]} · ctrl {p[4]} · status {p[5]}"
            elif kind=="CFM_DROPPED":self.last_cfm=f"Пропущено подтверждений: {p[2]}"
            elif kind=="BITEM" and len(p)>=8:
                data=hexbytes(p[7])
                self.browse.append({"link":i,"type":number(p[3]),"uid":p[4],"name":decode(data,number(p[5])),"original":number(p[6]),"raw":data})
            elif kind=="BEND" and len(p)>=4:self.browse_status=p[3]
            elif i in (0,1):
                l=self.links[i]
                if kind=="LINK" and len(p)>=4:
                    if p[3]=="DOWN":self.links[i]=Link()
                    else:l.connected=True
                elif kind=="TRACK":
                    l.metadata.clear();l.fragments.clear();l.position=l.length=None;l.meta_result=""
                elif kind=="STATUS" and len(p)>=4:l.status=p[3]
                elif kind=="TIME" and len(p)>=5:l.position=number(p[3]);l.length=number(p[4])
                elif kind=="META" and len(p)>=8:
                    attr,charset,offset,original=map(int,p[3:7])
                    data=hexbytes(p[7])
                    if offset==0:l.fragments[attr]=(charset,original,bytearray())
                    if attr in l.fragments:
                        cs,total,buf=l.fragments[attr]
                        if offset==len(buf) and cs==charset and total==original:buf.extend(data)
                        else:l.fragments.pop(attr,None)
                elif kind=="META_END" and len(p)>=4:
                    l.meta_result=p[3]
                    if p[3] in ("OK","TRUNCATED"):
                        l.metadata={a:decode(v[2],v[0])+("…" if len(v[2])<v[1] else "") for a,v in l.fragments.items()}
                    l.fragments.clear()
        return tag,parts

class App:
    def __init__(self,root):
        self.root=root;self.model=Model();self.port=None;self.rx=bytearray();self.seq=0
        self.pending={};self.peer_pending={};self.history=[];self.listing=False;self.list_deadline=0;self.rendered_volume=None
        root.title("CDCEMU2000 · QCC300x UART Test")
        root.geometry("860x690");root.minsize(760,610)
        style=ttk.Style(root)
        if "vista" in style.theme_names():style.theme_use("vista")
        root.columnconfigure(0,weight=1);root.rowconfigure(2,weight=1)
        top=ttk.Frame(root,padding=(10,8));top.grid(row=0,column=0,sticky="ew")
        ttk.Label(top,text="COM-порт").pack(side="left")
        self.com=tk.StringVar();self.port_combo=ttk.Combobox(top,width=12,textvariable=self.com,state="readonly");self.port_combo.pack(side="left",padx=5)
        ttk.Button(top,text="↻",width=4,command=self.refresh_ports).pack(side="left")
        self.connect_button=ttk.Button(top,text="Подключить",command=self.toggle_port);self.connect_button.pack(side="left",padx=6)
        self.connection=tk.StringVar(value="Отключено · 38400 8N1")
        ttk.Label(top,textvariable=self.connection).pack(side="left",padx=8)
        self.auto=tk.BooleanVar(value=True);ttk.Checkbutton(top,text="Опрос",variable=self.auto).pack(side="right")
        now=ttk.LabelFrame(root,text="Воспроизведение",padding=10);now.grid(row=1,column=0,sticky="ew",padx=10,pady=(0,8))
        now.columnconfigure(0,weight=1)
        self.title=tk.StringVar(value="Нет данных");ttk.Label(now,textvariable=self.title,font=("Segoe UI",15,"bold")).grid(row=0,column=0,sticky="w")
        self.artist=tk.StringVar(value="—");ttk.Label(now,textvariable=self.artist).grid(row=1,column=0,sticky="w")
        self.info=tk.StringVar(value="—");ttk.Label(now,textvariable=self.info).grid(row=2,column=0,sticky="w")
        self.time=tk.StringVar(value="--:-- / --:--");ttk.Label(now,textvariable=self.time).grid(row=3,column=1,sticky="e")
        self.progress=ttk.Progressbar(now,maximum=100);self.progress.grid(row=3,column=0,sticky="ew",padx=(0,10),pady=5)
        c=ttk.Frame(now);c.grid(row=4,column=0,columnspan=2,sticky="w")
        for label,cmd in [("⏮","PREV"),("▶","PLAY"),("Ⅱ","PAUSE"),("■","STOP"),("⏭","NEXT"),("⏪","SEEK REW"),("⏩","SEEK FF"),("Обновить","GETSTATUS"),("Метаданные","META")]:
            ttk.Button(c,text=label,width=10 if len(label)>2 else 4,command=lambda cmd=cmd:self.send(cmd)).pack(side="left",padx=2)
        book=ttk.Notebook(root);book.grid(row=2,column=0,sticky="nsew",padx=10)
        self.devices=ttk.Frame(book,padding=10);self.audio=ttk.Frame(book,padding=10);self.browser=ttk.Frame(book,padding=10);self.logpage=ttk.Frame(book,padding=8)
        for tab,name in [(self.devices,"Устройства"),(self.audio,"Аудио и звонки"),(self.browser,"Медиатека"),(self.logpage,"UART-журнал")]:book.add(tab,text=name)
        self.make_devices();self.make_audio();self.make_browser();self.make_log()
        bottom=ttk.Frame(root,padding=(10,6));bottom.grid(row=3,column=0,sticky="ew")
        self.raw=tk.StringVar();ent=ttk.Entry(bottom,textvariable=self.raw);ent.pack(side="left",fill="x",expand=True)
        ent.bind("<Return>",lambda _:self.send_raw())
        ttk.Button(bottom,text="Послать",command=self.send_raw).pack(side="left",padx=6)
        ttk.Button(bottom,text="PING",command=lambda:self.send("PING")).pack(side="left")
        root.protocol("WM_DELETE_WINDOW",self.close)
        self.refresh_ports();root.after(40,self.tick);root.after(1500,self.poll)
    def buttons(self,parent,items):
        bar=ttk.Frame(parent);bar.pack(fill="x",anchor="w",pady=3)
        for label,fn in items:ttk.Button(bar,text=label,command=fn).pack(side="left",padx=3)
        return bar
    def make_devices(self):
        self.linkinfo=tk.StringVar(value="Связи AVRCP: —");ttk.Label(self.devices,textvariable=self.linkinfo).pack(anchor="w")
        self.buttons(self.devices,[("Телефон 0",lambda:self.send("SELECT 0")),("Телефон 1",lambda:self.send("SELECT 1")),("Переключить",lambda:self.send("SWITCH")),("Состояние",lambda:self.send("SNAPSHOT"))])
        self.buttons(self.devices,[("Сопряжение",lambda:self.send("PAIR ON")),("Отменить",lambda:self.send("PAIR OFF")),("Переподключить",lambda:self.send("RECONNECT")),("Список",self.refresh_pdl)])
        self.pdl_tree=ttk.Treeview(self.devices,columns=("name","mac","profiles","connected"),show="headings",height=7)
        for col,title,w in [("name","Имя",220),("mac","MAC",150),("profiles","Профили",85),("connected","Связь",85)]:
            self.pdl_tree.heading(col,text=title);self.pdl_tree.column(col,width=w)
        self.pdl_tree.pack(fill="both",expand=True,pady=4)
        self.buttons(self.devices,[("Имя",lambda:self.device_action("NAME")),("Подключить",lambda:self.device_action("CONNECT")),("Отключить",lambda:self.device_action("DISCONNECT")),("Удалить",lambda:self.device_action("REMOVE"))])
    def make_audio(self):
        self.audio.columnconfigure(0,weight=1)
        vol=ttk.LabelFrame(self.audio,text="Громкость",padding=8);vol.pack(fill="x")
        row=ttk.Frame(vol);row.pack(fill="x");self.vol=tk.IntVar(value=50)
        ttk.Scale(row,from_=0,to=100,variable=self.vol).pack(side="left",fill="x",expand=True)
        ttk.Button(row,text="Установить",command=lambda:self.send(f"VOL {self.vol.get()}")).pack(side="left",padx=5)
        self.buttons(vol,[("−",lambda:self.send("VOL DOWN")),("+",lambda:self.send("VOL UP")),("Mute",lambda:self.send("MUTE ON")),("Unmute",lambda:self.send("MUTE OFF")),("Уровень",lambda:self.send("VOL?"))])
        mode=ttk.LabelFrame(self.audio,text="Режим воспроизведения",padding=8);mode.pack(fill="x",pady=6)
        row=ttk.Frame(mode);row.pack(fill="x")
        ttk.Label(row,text="Shuffle").pack(side="left")
        self.shuffle=ttk.Combobox(row,values=["Off","All","Group"],state="readonly",width=12);self.shuffle.current(0);self.shuffle.pack(side="left",padx=4)
        ttk.Button(row,text="Применить",command=lambda:self.send(f"SHUFFLE {self.shuffle.current()+1}")).pack(side="left")
        ttk.Label(row,text="Repeat").pack(side="left",padx=(18,0))
        self.repeat=ttk.Combobox(row,values=["Off","Single","All","Group"],state="readonly",width=12);self.repeat.current(0);self.repeat.pack(side="left",padx=4)
        ttk.Button(row,text="Применить",command=lambda:self.send(f"REPEAT {self.repeat.current()+1}")).pack(side="left")
        calls=ttk.LabelFrame(self.audio,text="HFP",padding=8);calls.pack(fill="x",pady=6)
        self.callinfo=tk.StringVar(value="Состояние: ?");ttk.Label(calls,textvariable=self.callinfo).pack(anchor="w")
        self.buttons(calls,[("Принять",lambda:self.send("CALL ANSWER")),("Отклонить",lambda:self.send("CALL REJECT")),("Завершить",lambda:self.send("CALL END")),("Состояние",lambda:self.send("CALL STATE"))])
        self.codecinfo=tk.StringVar(value="Кодек: —");ttk.Label(self.audio,textvariable=self.codecinfo).pack(anchor="w",pady=5)
        self.buttons(self.audio,[("Кодек",lambda:self.send("CODEC")),("CAPS",lambda:self.send("CAPS"))])
    def make_browser(self):
        row=ttk.Frame(self.browser);row.pack(fill="x")
        self.scope=ttk.Combobox(row,values=["NP","PLAYERS","FILES"],width=12,state="readonly");self.scope.current(0);self.scope.pack(side="left")
        self.start=tk.IntVar(value=0);ttk.Spinbox(row,from_=0,to=65530,increment=5,textvariable=self.start,width=8).pack(side="left",padx=5)
        ttk.Button(row,text="Список",command=self.browse_list).pack(side="left")
        ttk.Button(row,text="Далее +5",command=lambda:self.browse_next()).pack(side="left",padx=3)
        ttk.Button(row,text="Вверх",command=lambda:self.send("BPATH UP")).pack(side="left")
        self.btree=ttk.Treeview(self.browser,columns=("kind","name","uid"),show="headings",height=8)
        for c,h,w in [("kind","Тип",75),("name","Название",340),("uid","UID",175)]:self.btree.heading(c,text=h);self.btree.column(c,width=w)
        self.btree.pack(fill="both",expand=True,pady=5)
        self.buttons(self.browser,[("Открыть / выбрать",self.browse_open),("Воспроизвести",self.browse_play),("Активный плеер",self.browse_address)])
        self.binfo=tk.StringVar(value="Ожидание");ttk.Label(self.browser,textvariable=self.binfo).pack(anchor="w")
    def make_log(self):
        self.logpage.rowconfigure(0,weight=1);self.logpage.columnconfigure(0,weight=1)
        self.logwidget=tk.Text(self.logpage,font=("Consolas",9),wrap="none",height=10,state="disabled")
        self.logwidget.grid(row=0,column=0,sticky="nsew")
        sy=ttk.Scrollbar(self.logpage,command=self.logwidget.yview);sy.grid(row=0,column=1,sticky="ns");self.logwidget.configure(yscrollcommand=sy.set)
        row=ttk.Frame(self.logpage);row.grid(row=1,column=0,sticky="w",pady=5)
        ttk.Button(row,text="Сохранить",command=self.save_log).pack(side="left")
        ttk.Button(row,text="Очистить",command=self.clear_log).pack(side="left",padx=5)
        self.cfminfo=tk.StringVar(value="Подтверждения: —");ttk.Label(row,textvariable=self.cfminfo).pack(side="left",padx=7)
    def refresh_ports(self):
        ports=[p.device for p in list_ports.comports()] if list_ports else []
        self.port_combo["values"]=ports
        if ports and self.com.get() not in ports:self.com.set(ports[0])
    def toggle_port(self):
        if self.port:self.disconnect();return
        if not serial:messagebox.showerror("pyserial","Запусти install.cmd для установки pyserial.");return
        if not self.com.get():messagebox.showwarning("COM","Выбери COM-порт.");return
        try:
            s=serial.Serial();s.port=self.com.get();s.baudrate=38400;s.timeout=0;s.write_timeout=.3
            s.rtscts=False;s.dsrdtr=False;s.xonxoff=False;s.dtr=False;s.rts=False;s.open()
            self.port=s;self.model=Model();self.pending.clear();self.peer_pending.clear();self.rx.clear()
            self.connect_button.configure(text="Отключить")
            self.connection.set(f"{s.port} · подключено")
            for cmd in ("PING","VERSION","DEVICE"):self.send(cmd)
        except Exception as e:messagebox.showerror("COM",str(e))
    def disconnect(self):
        if self.port:
            try:self.port.close()
            except Exception:pass
        self.port=None;self.pending.clear();self.peer_pending.clear();self.listing=False;self.connect_button.configure(text="Подключить")
        self.connection.set("Отключено · 38400 8N1")
    def send(self,cmd):
        cmd=cmd.strip()
        if not self.port:return False
        if not cmd or len(cmd)>54 or "\n" in cmd or "\r" in cmd:return False
        tag=None
        if self.model.version>=3:
            self.seq=self.seq%65535+1;tag=self.seq;line=f"@{tag} {cmd}"
        else:line=cmd
        try:
            self.port.write((line+"\r\n").encode("ascii"));self.log("TX",line)
            if tag is not None:
                self.pending[tag]=(cmd,time.monotonic()+5)
                if cmd in ("PLAY","PAUSE","TOGGLE","NEXT","PREV","STOP","SEEK FF","SEEK REW"):
                    self.peer_pending[tag]=(cmd,time.monotonic()+9,2,True)
            return True
        except Exception as e:self.log("ERR",str(e));self.disconnect();return False
    def send_raw(self):
        if self.send(self.raw.get()):self.raw.set("")
    def poll(self):
        if self.port and self.auto.get():
            self.send("DEVICE");self.send("STATUS");self.send("TIME")
        self.root.after(1500,self.poll)
    def tick(self):
        if self.port:
            try:
                n=self.port.in_waiting
                if n:self.rx.extend(self.port.read(min(n,8192)))
                while b"\n" in self.rx:
                    raw,_,rest=self.rx.partition(b"\n");self.rx=bytearray(rest)
                    self.on_line(raw.strip(b"\r").decode("ascii",errors="replace"))
                if len(self.rx)>8192:self.rx.clear();self.log("ERR","RX line too long")
            except Exception as e:self.log("ERR",str(e));self.disconnect()
        now=time.monotonic()
        for tag,(cmd,deadline) in list(self.pending.items()):
            if now>deadline:self.pending.pop(tag,None);self.log("TIMEOUT",f"{tag} {cmd}")
        for tag,(cmd,deadline,left,ok) in list(self.peer_pending.items()):
            if now>deadline:self.peer_pending.pop(tag,None);self.log("ACK TIMEOUT",f"{tag} {cmd}: {left} подтверждений не получено")
        if self.listing and now>self.list_deadline:self.listing=False;self.log("TIMEOUT","PDL")
        self.root.after(40,self.tick)
    def on_line(self,line):
        self.log("RX",line)
        try:
            old_version=self.model.version;tag,parts=self.model.feed(line)
            if tag is not None:
                self.pending.pop(tag,None)
                if parts and parts[0]=="ERR":self.peer_pending.pop(tag,None)
            if len(parts)>=6 and parts[:2]==["EVT","ACK"]:
                tid=number(parts[3]);success=parts[5]=="0"
                if tid in self.peer_pending:
                    cmd,deadline,left,all_ok=self.peer_pending[tid]
                    left-=1;all_ok=all_ok and success
                    if left<=0:
                        self.peer_pending.pop(tid,None);self.log("PEER",f"{tid} {cmd}: {'OK' if all_ok else 'REJECTED'}")
                    else:self.peer_pending[tid]=(cmd,deadline,left,all_ok)
            if parts and parts[0]=="PDL":
                if self.listing and len(parts)>1:
                    if parts[1]=="END":self.listing=False
                    elif number(parts[1]) is not None and number(parts[1])<31:
                        self.list_deadline=time.monotonic()+5;self.root.after(30,lambda i=int(parts[1])+1:self.send(f"PDL {i}"))
                    else:self.listing=False
            if self.model.version!=old_version and self.model.version>=3:
                self.send("CAPS");self.send("SNAPSHOT")
            self.render()
        except (ValueError,IndexError,TypeError) as e:self.log("PARSE",str(e))
    def render(self):
        m=self.model;idx=m.active
        self.connection.set(f"{self.port.port if self.port else 'COM'} · UART/{m.version or '?'}")
        l=m.links[idx] if idx in (0,1) else Link()
        self.title.set(l.metadata.get(1,"Нет метаданных"));self.artist.set(" · ".join(filter(None,[l.metadata.get(2),l.metadata.get(3)])) or "—")
        self.info.set(f"Телефон {idx if idx is not None else '—'} · {l.status} · {m.codec}")
        self.time.set(f"{duration(l.position)} / {duration(l.length)}")
        self.progress["value"]=min(100,100*l.position/l.length) if l.length and l.position is not None else 0
        self.linkinfo.set("   |   ".join(f"{i}: {'UP' if v.connected else 'DOWN'} {v.mac} {v.status}" for i,v in enumerate(m.links)))
        if m.volume is not None and m.volume!=self.rendered_volume:self.vol.set(m.volume);self.rendered_volume=m.volume
        self.codecinfo.set("Кодек: "+m.codec);self.callinfo.set("HFP: "+" / ".join({"0":"Idle","1":"Входящий","2":"Удержан входящий","3":"Исходящий","4":"Активный","5":"Ожидание","6":"Исходящий 2","7":"Удержан + активный","8":"Удержан","9":"Конференция","65535":"Нет связи"}.get(s,s) for s in m.calls));self.cfminfo.set("Подтверждения: "+(m.last_cfm or "—"))
        existing=set(self.pdl_tree.get_children())
        for i,d in sorted(m.pdl.items()):
            ident=str(i);values=(d["name"] or "—",d["mac"],d["profiles"],"Да" if d["connected"] else "Нет")
            if ident in existing:self.pdl_tree.item(ident,values=values);existing.remove(ident)
            else:self.pdl_tree.insert("","end",iid=ident,values=values)
        for ident in existing:self.pdl_tree.delete(ident)
        existing=set(self.btree.get_children())
        for i,d in enumerate(m.browse):
            ident=str(i);values=({1:"Плеер",2:"Папка",3:"Трек"}.get(d["type"],"?"),d["name"]+("…" if d["original"] is not None and len(d["raw"])<d["original"] else ""),d["uid"])
            if ident in existing:self.btree.item(ident,values=values);existing.remove(ident)
            else:self.btree.insert("","end",iid=ident,values=values)
        for ident in existing:self.btree.delete(ident)
        self.binfo.set(f"Элементов: {len(m.browse)} · статус: {m.browse_status or '—'}")
    def refresh_pdl(self):
        if not self.port:return
        self.model.pdl.clear();self.render();self.listing=True;self.list_deadline=time.monotonic()+5;self.send("PDL 0")
    def device_action(self,action):
        sel=self.pdl_tree.selection()
        if not sel:return
        i=int(sel[0])
        if action=="REMOVE" and not messagebox.askyesno("Удалить сопряжение",f"Удалить {self.model.pdl[i]['mac']}?"):return
        self.send(f"{action} {i}")
    def browse_list(self):
        self.model.browse.clear();self.model.browse_status="ожидание";self.render()
        self.send(f"BROWSE {self.scope.get()} {self.start.get()}")
    def browse_next(self):
        self.start.set(min(65530,self.start.get()+5));self.browse_list()
    def selected_browse(self):
        s=self.btree.selection()
        return self.model.browse[int(s[0])] if s else None
    def browse_open(self):
        d=self.selected_browse()
        if not d:return
        if d["type"]==1:self.send(f"BPLAYER {int(d['uid'],16)}");self.scope.set("FILES")
        elif d["type"]==2:self.send("BPATH DOWN "+d["uid"])
        else:self.browse_play()
    def browse_address(self):
        d=self.selected_browse()
        if d and d["type"]==1:self.send(f"BADDRESS {int(d['uid'],16)}")
    def browse_play(self):
        d=self.selected_browse()
        if d and d["type"] in (2,3) and self.scope.get() in ("NP","FILES"):self.send(f"BPLAY {self.scope.get()} {d['uid']}")
    def log(self,kind,line):
        entry=f"{datetime.datetime.now():%H:%M:%S.%f}"[:-3]+f" {kind:7} {line}"
        self.history.append(entry);self.logwidget.configure(state="normal");self.logwidget.insert("end",entry+"\n")
        if int(self.logwidget.index("end-1c").split(".")[0])>1500:self.logwidget.delete("1.0","300.0")
        self.logwidget.see("end");self.logwidget.configure(state="disabled")
    def save_log(self):
        path=filedialog.asksaveasfilename(defaultextension=".txt",filetypes=[("Text log","*.txt")])
        if path:Path(path).write_text("\n".join(self.history),encoding="utf-8")
    def clear_log(self):
        self.history.clear();self.logwidget.configure(state="normal");self.logwidget.delete("1.0","end");self.logwidget.configure(state="disabled")
    def close(self):self.disconnect();self.root.destroy()

def selftest():
    m=Model();m.feed("READY CDCEMU UART/3");assert m.version==3
    assert m.feed("RSP 42 DEVICE 1 LINKS 2")[0]==42
    m.feed("EVT LINK 1 UP");m.feed("EVT TRACK 1 CHANGED")
    song="Тест 🎵".encode("utf-8")
    m.feed(f"EVT META 1 1 106 0 {len(song)} {song[:5].hex()}")
    m.feed(f"EVT META 1 1 106 5 {len(song)} {song[5:].hex()}")
    m.feed("EVT META_END 1 OK")
    assert m.links[1].metadata[1]=="Тест 🎵"
    m.feed("EVT TIME 1 1200 200000");assert m.links[1].length==200000
    m.feed("PDL 0 AABBCCDDEEFF 3 1");m.feed("EVT NAME AABBCCDDEEFF 0 50686f6e65")
    assert m.pdl[0]["name"]=="Phone"
    m.feed("EVT BITEM 1 3 0000000000000001 106 4 54657374")
    assert m.browse[0]["name"]=="Test"
    m.feed("EVT LINK 1 DOWN");assert not m.links[1].connected
    print("UART parser self-test PASSED")
if __name__=="__main__":
    if "--selftest" in sys.argv:selftest()
    else:
        root=tk.Tk();app=App(root)
        if "--smoke" in sys.argv:root.withdraw();root.update();root.after(100,app.close)
        root.mainloop()
