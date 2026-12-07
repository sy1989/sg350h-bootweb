'use strict';
const $=id=>document.getElementById(id);let state=null,token='',sending=false,polling=false,maxUpload=144*1024*1024;
const models={'star_sg350h':'SG350H'};
const model=()=>state&&(state.model||models[state.board]||state.board)||'设备';
const themeKey='bootweb-theme';
function applyTheme(mode){const dark=mode==='dark';document.documentElement.dataset.theme=dark?'dark':'light';$('theme').textContent=dark?'亮色':'暗色';}
let savedTheme=null;try{savedTheme=localStorage.getItem(themeKey);}catch(e){}
applyTheme(savedTheme||'light');
$('theme').onclick=()=>{const next=document.documentElement.dataset.theme==='light'?'dark':'light';try{localStorage.setItem(themeKey,next);}catch(e){}applyTheme(next);};
/* Basic view hides the partition cards. On the vendor table the whole-dump
 * restore already covers every partition (U-Boot code excluded), and on ZWRT
 * there is exactly one system partition to write (kernel1) plus the UBI
 * rebuild -- fifteen identical cards were noise, not information. 高级模式
 * brings the per-partition cards back for a single kernel/usercfg/plugin
 * image; the choice is remembered per browser. */
const advKey='bootweb-advanced';let advanced=false;try{advanced=localStorage.getItem(advKey)==='1';}catch(e){}
/* Auto-fix bootcmd after a self-upgrade: on by default (an upgrade that leaves
 * bootcmd pointing at 0x4300000 without the chain is the common way to lose the
 * page), remembered per browser once the operator touches the box. Checking it
 * is the authorization to write env -- no second prompt. */
const fixKey='bootweb-bootcmd-autofix';let autoFix=true;
try{const s=localStorage.getItem(fixKey);if(s!==null)autoFix=s==='1';}catch(e){}
$('advMode').checked=advanced;
$('autoFix').checked=autoFix;
$('autoFix').onchange=()=>{autoFix=$('autoFix').checked;try{localStorage.setItem(fixKey,autoFix?'1':'0');}catch(e){}};
$('advMode').onchange=()=>{advanced=$('advMode').checked;try{localStorage.setItem(advKey,advanced?'1':'0');}catch(e){}
drawnSig='';drawParts(true);detectWhole();buttons();};
/* The left column switches between five pages: the system page, the partition
 * work, the whole dump, and the bootweb/env corner. The device serves one
 * document, so this is a display switch, not a navigation -- nothing is lost
 * when switching back. */
let view='parts';
/* ZWRT is the layout bootweb installs, so that table leads with the system page:
 * 系统刷写 sorts above 分区刷写 (grid order, no DOM churn; whole-flash is hidden
 * there anyway) and is where the page lands. The vendor table keeps its order --
 * single-partition restore is its job. The landing happens once, on the first
 * table resolve, so a later switch back to 分区刷写 sticks through the refresh. */
let viewPicked=false;
const sysFirst=()=>tableNow()==='zwrt';
function navOrder(){$('vSys').style.order=sysFirst()?'-1':'';}
function pickDefaultView(){if(viewPicked||!state||!isSG())return;viewPicked=true;
showView(sysFirst()?'sys':'parts');}
/* The table dropdown is the one control every page needs -- it decides what a
 * write is checked against -- so it stays at the top of the column; only the
 * jump list under it belongs to the partition page. The whole-flash page
 * slices the vendor table, so it does not exist while ZWRT is selected. */
const wholeAvail=()=>tableNow()!=='zwrt';
function showView(v){
if(v==='whole'&&!wholeAvail())v='parts';
view=v;
navOrder();
$('restoreSel').classList.toggle('hidden',!isSG()||v!=='parts');
$('viewWhole').classList.toggle('hidden',!isSG()||v!=='whole');
$('viewSys').classList.toggle('hidden',!isSG()||v!=='sys');
$('viewRam').classList.toggle('hidden',!isSG()||v!=='ramboot');
$('viewTools').classList.toggle('hidden',!isSG()||v!=='tools');
$('viewDiag').classList.toggle('hidden',!isSG()||v!=='diag');
$('pnav').hidden=v!=='parts';
$('vWhole').classList.toggle('hidden',!wholeAvail());
$('vParts').classList.toggle('on',v==='parts');$('vWhole').classList.toggle('on',v==='whole');$('vSys').classList.toggle('on',v==='sys');$('vRam').classList.toggle('on',v==='ramboot');$('vTools').classList.toggle('on',v==='tools');$('vDiag').classList.toggle('on',v==='diag');
if(v==='tools')loadBootcmd();}
/* The self test never runs by itself. It reads the NAND twice and it is the
 * only page that talks to hardware without the operator having asked, so the
 * run always comes from the button. */
$('vParts').onclick=()=>showView('parts');$('vWhole').onclick=()=>showView('whole');$('vSys').onclick=()=>showView('sys');$('vRam').onclick=()=>showView('ramboot');$('vTools').onclick=()=>showView('tools');$('vDiag').onclick=()=>showView('diag');
/* Read-only self test. The device returns level 2/1/0 per item; this function
 * only paints them, so a message change can never turn a red row green. */
async function runDiag(){
const box=$('diagList'),ms=$('diagMs');box.textContent='';ms.textContent='运行中…';
try{
const r=await fetch('/api/diag',{cache:'no-store'});const v=await r.json();
if(!r.ok)throw Error(v.error||('HTTP '+r.status));
(v.items||[]).forEach(it=>{
const row=document.createElement('div');row.className='dg l'+it.level;
const dot=document.createElement('i');
const name=document.createElement('b');name.textContent=it.id;
const det=document.createElement('span');det.textContent=it.detail;
row.append(dot,name,det);box.append(row);});
ms.textContent=(v.ms||0)+' ms';
const sb=$('diagSerialBox');sb.hidden=!v.serial;
if(v.serial){$('diagSerial').textContent=v.serial;
 const m=/relocaddr=0x([0-9a-f]{1,16})/i.exec(v.serial);
 if(m){const reloc=parseInt(m[1],16),top=0xa0000000;
  const spare=(top-reloc)/1048576;
  const row=document.createElement('div');row.className='dg l2';
  const dot=document.createElement('i'),name=document.createElement('b'),det=document.createElement('span');
  /* The log prints a 32-bit field inside a 16-digit buffer (0x000000009ff41000),
   * so print the parsed value instead of the raw match, otherwise the leading
   * zeros look like a broken relocation base. */
  name.textContent='reloc';det.textContent='U-Boot 重定位 0x'+reloc.toString(16)+'，距 DRAM 顶 '+spare.toFixed(2)+' MiB';
  row.append(dot,name,det);box.append(row);}}
}catch(e){box.textContent='自检失败：'+e.message;ms.textContent='';}
}
$('diagRun').onclick=runDiag;
/* Same row renderer, but the device decides valid/pressed and the text; this
 * only paints. Kept out of runDiag() on purpose: the read touches two MMIO
 * apertures the vendor U-Boot may not map, and a fault there would kill the
 * service, so the operator asks for it explicitly. */
function dgRow(box,level,name,detail){
const row=document.createElement('div');row.className='dg l'+level;
const dot=document.createElement('i');
const b=document.createElement('b');b.textContent=name;
const s=document.createElement('span');s.textContent=detail;
row.append(dot,b,s);box.textContent='';box.append(row);}
$('keyRun').onclick=async()=>{
const box=$('keyList');box.textContent='';$('keyNote').textContent='读取中…';
try{
const r=await fetch('/api/key',{cache:'no-store'});const v=await r.json();
if(!r.ok)throw Error(v.error||('HTTP '+r.status));
dgRow(box,v.valid?(v.pressed?1:2):1,'mux='+v.mux+(v.claimed?' (原 '+v.mux_orig+')':'')+' '+v.dir,v.detail);
$('keyNote').textContent=v.pressed?'按住状态：松开后再读一次应变「松开」':'松开状态：按住不放再读一次应变「按下」';
}catch(e){box.textContent='读取失败：'+e.message;$('keyNote').textContent='';}
};
/* ---- 只读探测（页面版"串口命令"） --------------------------------------
 * 设备不提供通用命令接口（页面里出现 /api/cmd 是被测试明令禁止的），所以
 * 这里只认两个动词，翻译成两条固定的只读路由：
 *   bad  [地址] [块数]   -> GET /api/scan/<地址>/<块数>
 *   read <地址> [长度]   -> GET /api/read/<地址>/<长度>
 * 两条都不擦不写，也不带令牌。 */
function termAppend(text){const el=$('termOut');if(el.dataset.blank){el.textContent='';delete el.dataset.blank;}
el.textContent+=text;el.scrollTop=el.scrollHeight;}
const pad7=n=>'0x'+n.toString(16).padStart(7,'0');
const asHex=v=>/^0x/i.test(v)?v:'0x'+v;
const TERM_HELP='只支持两条只读命令：\n  bad  [地址] [块数]   默认 0x4300000 起 8 块（最多 64）\n  read <地址> [长度]   默认 0x20000（最多 0x100000）\n例：bad 0x4300000 8 / read 0x180000 0x80000\n';
async function runCmd(){
const q=$('cmdIn').value.trim();if(!q)return;
termAppend('> '+q+'\n');
const m=q.split(/\s+/),verb=(m[0]||'').toLowerCase();
try{
if(verb==='bad'){
const off=m[1]?asHex(m[1]):'0x4300000',n=m[2]||'8';
const r=await fetch('/api/scan/'+off+'/'+n,{cache:'no-store'}),v=await r.json();
if(!r.ok)throw Error(v.error||('HTTP '+r.status));
v.blocks.forEach(b=>termAppend('#'+b.n+' '+pad7(b.off)+' rc='+b.rc+(b.rc<0?'  查询失败（is_bad 返回 -1）':(b.rc?'  坏块':'  好'))+'\n'));
termAppend('好='+v.good+'  坏='+v.bad+'  查询失败='+v.err+'\n');
}else if(verb==='read'){
if(!m[1])throw Error('用法：read <地址> [长度]');
const off=asHex(m[1]),len=m[2]?asHex(m[2]):'0x20000';
const r=await fetch('/api/read/'+off+'/'+len,{cache:'no-store'}),v=await r.json();
if(!r.ok)throw Error(v.error||('HTTP '+r.status));
v.chunks.forEach(c=>termAppend(pad7(c.off)+(c.rc?('  读失败 rc='+c.rc):('  '+c.head+'  非FF='+c.nonff+'/'+c.len))+'\n'));
termAppend('成功='+v.ok+'  失败='+v.fail+'\n');
}else if(verb==='help'||verb==='?'){termAppend(TERM_HELP);}
else termAppend(TERM_HELP);
}catch(e){termAppend('失败：'+e.message+'\n');}
}
$('cmdRun').onclick=runCmd;
$('cmdIn').addEventListener('keydown',e=>{if(e.key==='Enter'){e.preventDefault();runCmd();}});
$('cmdCopy').onclick=()=>{const t=$('termOut').textContent;if(navigator.clipboard)navigator.clipboard.writeText(t);};
$('cmdClear').onclick=()=>{$('termOut').textContent='';};
async function pollSerial(){
try{
const r=await fetch('/api/log',{cache:'no-store'});if(!r.ok)return;
const t=await r.text();const el=$('serTail');
if(el.textContent!==t){el.textContent=t||'(空)';el.scrollTop=el.scrollHeight;}
}catch(e){}
}
setInterval(()=>{const v=$('viewDiag');if(v&&!v.hidden&&!document.hidden)pollSerial();},2000);
const layoutNote=v=>v.layout==='sg350h'||v.layout==='sg350h-stock'?'（左侧可切原厂/ZWRT 两张表）':'';
const mb=n=>Math.round(n/1048576);
const isSG=()=>state&&(state.layout==='sg350h'||state.layout==='sg350h-stock');
const runningTable=()=>state&&state.layout==='sg350h-stock'?'stock':state&&state.layout==='sg350h'?'zwrt':'';
const states={idle:'等待上传',receiving:'接收中',validating:'校验中',ready:'校验通过，等待明确确认（可直接做别的操作，会自动放弃本任务）',queued:'已确认，等待执行',writing:'正在擦写及读回校验',success:'写入及读回完成；尚待重启验证',failed:'任务失败，未报告成功',cancelled:'任务已取消'};
const pctOf=v=>v.total?Math.round(100*v.done/v.total):0;
function log(s){const b=$('logs');b.hidden=false;b.textContent+=(new Date().toLocaleTimeString()+' '+s+'\n');b.scrollTop=b.scrollHeight;}
/* A page-wide green banner for the moments that matter: something was just
 * written successfully and the operator should see it without hunting through
 * progress rows or the log. Stays until the next write starts overwrites it. */
function win(t){const b=$('win');b.textContent='✅ '+t;b.hidden=false;b.scrollIntoView({behavior:'smooth',block:'nearest'});}
/* A compacted restore stops at the partition end when new bad blocks leave no
 * slot for the tail. Say so once, with the size and whether it was padding. */
function warnTruncated(name,r){if(!r||!r.truncated)return;
log('注意：'+name+' 分区出现新坏块，尾部 '+(r.truncated/1024).toFixed(0)+' KiB 未写入（写到分区末尾即停，未越过边界）'+
(r.truncated_ff?'，尾部为 0xFF 填充，通常无影响':'，其中含非 0xFF 数据，该分区不完整'));}
async function post(path,body=''){const r=await fetch(path,{method:'POST',headers:{'X-Bootweb-Token':token,'Content-Type':'application/octet-stream'},body});const v=await r.json();if(!r.ok)throw Error(v.error||('HTTP '+r.status));return v;}
const hex=n=>'0x'+n.toString(16);
/* The pure arithmetic lives in core.js so tests/page_slice.js can require it;
 * these wrappers only bind the current /api/state to it. */
const geom=()=>BWCore.geom(state);
const wholeKind=size=>BWCore.wholeKind(size,geom());
const writableRuns=p=>BWCore.writableRuns(p,geom());
/* Slice size follows the device's advertised upload buffer, not a fixed cap:
 * at 120 MiB the largest stock partition (plugin_data, 99 MiB) fits in one
 * request. maxUpload is refilled from /api/state on every render. */
const buildPlan=(parts,kind,whole,fileBytes)=>BWCore.plan(parts,kind,whole,geom(),maxUpload,fileBytes);
/* Both SG350H tables, fetched once: the left column switches between the
 * vendor 14-partition table and the ZWRT concat table without a page reload. */
let tables=null,tableTried=false,tableId='',drawnSig='',cards=[],opened={},whole=null;
let envTried=false,autoKey='',lastPhase='',missLogged=false;
/* The whole-flash page has no cards of its own on screen, so its running
 * partition is reported on the line next to the button. */
let wholeNow='';
/* mtd numbers come from the vendor DTB partition order (src/fdt.c): mtd0 is
 * the whole-flash view, env is a sub-range of boot (no own mtd), and the
 * vendor labels are "parameter tags" / "plugin_data" / "GN25L95_datas".
 * Internal API names below stay unchanged -- only the display uses these. */
/* mtd numbers = vendor DTB order (src/fdt.c); index into these arrays is mtd.
 * env is boot's sub-range (no mtd). API names differ from DTB labels in 3
 * spots; L10 maps API name -> DTB label there. */
const AStock=['whole','boot','tags','kernel0','middleware','usercfg','kernel1','others','wlan','phoneapp0','osgi0','plugin','osgi1','phoneapp1','vid'];
const AZwrt=['boot','ubiconcat0','kernel1','others','tags','ubiconcat1','vid'];
const L10={tags:'parameter tags',plugin:'plugin_data',vid:'GN25L95_datas'};
const mtdOf=(id,name)=>{const i=(id==='stock'?AStock:id==='zwrt'?AZwrt:[]).indexOf(name);return [i,i<0?'':L10[name]||name];};
/* Name first, mtd in brackets: the operator reads the partition, not the index.
 * ZWRT's kernel1 is its system slot, so that card says so. */
const partLabel=(id,p)=>{const [i,n]=mtdOf(id,p.name);
return i<0?n:n+'（'+(id==='zwrt'&&p.name==='kernel1'?'ZWRT 系统分区 · ':'')+'mtd'+i+'）';};
const tableParts=()=>{const id=tableId||runningTable();const t=tables&&tables.find(x=>x.id===id);
return t?t.partitions:((state&&state.partitions)||[]);};
/* What the current table puts on screen. The vendor table has no advanced
 * mode at all: its fifteen partitions ARE the page (that is how a stock unit
 * gets repaired), so they are always listed. ZWRT is the opposite -- one
 * system slot plus the UBI rebuild is the whole story, everything else only
 * shows up behind 高级模式. */
const showAll=()=>tableNow()==='stock'||advanced;
/* env is not a card: it is boot's 512 KiB tail and its whole-block read/write
 * lives on the bootweb/env page. */
const visibleParts=()=>(showAll()?tableParts():tableParts().filter(p=>p.name==='kernel1')).filter(p=>p.name!=='env');
/* The "follow device" option used to read the same no matter what the device
 * actually booted into, so the operator could not tell which table a write
 * would be checked against. Name the resolved table right in the dropdown and
 * refresh it on every state push (a restore can reboot into the other table). */
const followLabel=()=>{const rt=runningTable();
  return '跟随设备当前布局（'+(rt==='stock'?'原厂 14 分区表':rt==='zwrt'?'ZWRT 7 分区表':'未识别')+'）';};
function refreshFollowLabel(){const s=$('ptable'),o=s&&s.firstChild;if(o&&o.value==='')o.textContent=followLabel();}
function fillTableSel(){const s=$('ptable'),cur=tableId;while(s.firstChild)s.removeChild(s.firstChild);
const o=document.createElement('option');o.value='';o.textContent=followLabel();s.appendChild(o);
for(const t of tables||[]){const x=document.createElement('option');x.value=t.id;
x.textContent=t.id==='stock'?'原厂 14 分区表':'ZWRT 7 分区表（concat UBI）';s.appendChild(x);}
if(cur&&[...s.options].some(o=>o.value===cur))s.value=cur;}
async function loadTables(){tableTried=true;try{const r=await fetch('/api/layouts',{cache:'no-store'});if(!r.ok)throw Error('HTTP '+r.status);tables=(await r.json()).tables||[];fillTableSel();drawWholeList();}catch(e){log('分区表列表不可用：'+e.message);}}
/* Whole-flash page lists the VENDOR DTB table verbatim: mtd0 whole-flash view,
 * mtd1 boot, ... mtd14 GN25L95_datas; env is boot's sub-range, not an mtd. */
function drawWholeList(){const box=$('wlist');if(!box)return;box.textContent='';
const stock=tables&&tables.find(t=>t.id==='stock'),parts=stock?stock.partitions:[];
AStock.forEach((name,i)=>{const p=name==='whole'?{size:0x10000000,offset:0}:parts.find(x=>x.name===name);if(!p)return;
const row=document.createElement('label'),t=document.createElement('span');
row.textContent=(L10[name]||name)+'（mtd'+i+'）  ';
t.textContent=(p.size/1048576).toFixed(1)+' MiB @ '+hex(p.offset)+(i===0?' · 整片视图':i===1?' · 默认跳过（BTL+U-Boot+env）':'');
t.className='hint';row.appendChild(t);box.appendChild(row);});}
/* Partitions the operator must unlock first. Only "boot" is left: it holds the
 * BTL + U-Boot code (0x0..0x180000, stage1 0x0..0x20000, stage2 after that)
 * that the device refuses in every configuration, so the rest of that span
 * (the env block) still needs an explicit unlock.
 * Everything else -- others incl. the running bootweb window, tags, vid, all
 * system partitions -- is writable without a gate (operator decision
 * 2026-12-03); the per-device data in tags/vid is called out in the
 * whole-restore confirmation instead. */
const LOCK={boot:'含 BTL（0x0–0x20000）与 U-Boot 代码（0x20000–0x180000），写坏只能串口救砖'};
const lockWhy=p=>LOCK[p.name]||(!p.writable?'含受保护块':'');
const locked=p=>!opened[p.name]&&!!lockWhy(p);
function unlock(p){if(!confirm('危险操作：'+p.name+' 属于受保护分区。\n'+lockWhy(p)+'。\n\n解锁后设备仍会拒绝写 BTL 与 U-Boot 代码（0x0–0x180000），但这段其余内容写错可能导致无法开机，只能靠串口救砖。\n\n确认解锁本次会话？'))return;
opened[p.name]=1;log('已解锁 '+p.name+'：仅本次页面会话有效');drawParts(true);}
/* Unlocking is a view gate, not a selection: the card is clicked by hand and
 * only that one partition opens for this page session. */
async function cardPick(c){const f=c.file.files[0];
if(!f){c.note.textContent='';c.note.className='pd';
 if(c.bw){c.bw.hidden=true;c.bwBlank=false;}buttons();return;}
const k=BWCore.fileKind(f.size,c.p,geom(),maxUpload);c.kind=k;
/* Follow the detected shape until the operator locks a mode by hand. */
if(!c.modeTouched&&k.ok&&k.mode)c.mode.value=k.mode;
c.note.textContent=f.name+' · '+(f.size/1048576).toFixed(2)+' MiB — '+k.note+(c.mode.value&&c.mode.value!==k.mode?'（手动'+c.mode.value+'）':'');c.note.className='pd '+(k.ok?'good':'bad');buttons();
await scanOthers(c,f);buttons();}
function drawParts(force){const id=tableId||runningTable();
/* Cards and the jump list follow mtd order (flash layout order), not the API
 * table's grouping -- the mtd numbers are printed on them, so they must read
 * in sequence. visibleParts() already returns a fresh array. */
const parts=visibleParts().sort((a,b)=>mtdOf(id,a.name)[0]-mtdOf(id,b.name)[0]);
const sig=id+'|'+(showAll()?'all':'one')+'|'+parts.map(p=>p.name+(opened[p.name]?'+':'')).join(',');
if(!force&&sig===drawnSig)return;drawnSig=sig;
const box=$('cards'),nav=$('pnav');box.textContent='';nav.textContent='';cards=[];
/* The jump list is redrawn on every refresh, so it has to re-apply the page
 * gate too, or a refresh would bring it back on the other pages. */
nav.hidden=view!=='parts'||!parts.length;
$('pnote').textContent=id?(id===runningTable()?'与设备当前运行的分区表一致。':'与设备当前运行的表不同：写入按此表校验；两表物理重叠（kernel0=ubiconcat0，usercfg…plugin=ubiconcat1）。'):'';
for(const p of parts){const lock=locked(p),el=document.createElement('div'),ph=document.createElement('div');
const b=document.createElement('b'),sz=document.createElement('span');
const note=document.createElement('div'),row=document.createElement('div');
const file=document.createElement('input'),mode=document.createElement('select'),btn=document.createElement('button');
const prog=document.createElement('div'),bar=document.createElement('progress'),st=document.createElement('span');
el.id='pc-'+p.name;el.className='pc'+(lock?' locked':'');
ph.className='ph';
b.textContent=partLabel(id,p);sz.className='sz';
sz.textContent=(p.size/1048576).toFixed(1)+' MiB @ '+hex(p.offset)+(p.raw?' · 固定偏移':'')+(lock?' · 受保护':'');
ph.append(b,sz);note.className='pd';
row.className='row';file.type='file';file.setAttribute('aria-label',p.name+' 镜像');btn.type='button';
for(const [v,t] of [['','自动判别'],['padbad','padbad 绝对偏移'],['skipbad','skipbad 紧凑'],['oob','oob 带 spare']]){const o=document.createElement('option');o.value=v;o.textContent=t;mode.appendChild(o);}
row.append(file,mode,btn);
/* One progress line directly under this card's write button -- bar plus what
 * it is doing right now -- and it stays out of the way until there is
 * something to report. */
prog.className='prow';prog.hidden=true;bar.className='pbar';bar.max=100;bar.value=0;st.className='hint';
prog.append(bar,st);el.append(ph,note,row,prog);
const c={p,el,file,mode,btn,note,prow:prog,bar,st};note.textContent=lock?'受保护：'+lockWhy(p)+'。点击卡片解锁（会再确认一次）。':'';
if(lock){file.disabled=mode.disabled=true;btn.textContent='解锁';btn.onclick=()=>unlock(p);
 el.onclick=e=>{if(e.target!==btn)unlock(p);};}
else{btn.textContent='刷写';file.onchange=()=>cardPick(c);mode.onchange=()=>{c.modeTouched=!!mode.value;cardPick(c);};btn.onclick=()=>writeCard(c);}
if(p.name==='others'&&!lock){
 /* The image decides whether bootweb survives, so the warning belongs on the
  * card, next to the file picker -- not in a dialog after the fact. */
 const w=document.createElement('p');w.className='warning pcwarn';w.hidden=true;
 const line=document.createElement('span');
 const lab=document.createElement('label'),bx=document.createElement('input');
 bx.type='checkbox';
 lab.append(bx,document.createTextNode(' 同时恢复 bootcmd（不打算重刷 bootweb 时勾选，否则重启会卡在空 bootweb 上）'));
 w.append(line,lab);el.insertBefore(w,row);
 c.bw=w;c.bwLine=line;c.bwBox=bx;
}
box.appendChild(el);cards.push(c);
/* The left list reads mtd first (mtd1（boot）), so the indices line up in a
 * column and the partition names start at the same x. */
const a=document.createElement('a');a.href='#pc-'+p.name;
const [mi,mn]=mtdOf(id,p.name),k=document.createElement('b'),sn=document.createElement('span');
k.textContent=mi<0?'':'mtd'+mi;sn.textContent=mi<0?mn:'（'+mn+'）';a.append(k,sn);
if(lock)a.className='off';const t=document.createElement('i');t.textContent=(lock?'锁 · ':'')+(p.size/1048576)+' MiB';a.appendChild(t);nav.appendChild(a);}
buttons();}
/* Whole-flash restore now lives on its own page and is fixed to the VENDOR
 * table; it no longer ticks the per-partition cards. Those cards take their
 * own files, so selecting a whole dump cannot silently change a card's target. */
function autoCheck(){}
async function detectWhole(){const f=$('rfile').files[0];whole=f&&wholeVisible()?wholeKind(f.size):null;
$('rname').textContent=f?f.name+' · '+(f.size/1048576).toFixed(2)+' MiB':'未选择文件';
if(!f){$('wsum').textContent='';$('wbwLine').hidden=true;buttons();return;}
if(!whole){$('wsum').textContent='不是整片备份（'+f.size+' 字节）：只接受 256 MiB 原厂整片 dump；单分区镜像请到「分区刷写」页。';buttons();return;}
const head='识别为整片备份（'+(whole.oob?'带 OOB，每页 '+whole.stride+' 字节':'不带 OOB')+'），按原厂表切片。';
/* A whole dump is addressed in absolute flash offsets, so the very bytes that
 * will land on 0x4300000 are at 0x4300000 in the file. Same check as the
 * "others" card: an empty window means this restore erases bootweb. */
const r=await bootwebScan(f,BOOTWEB_AT,whole.oob?whole.stride:geom().page);
if(r==='blank'){$('wsum').textContent=head+'bootweb 窗口（0x4300000–0x4700000）是空的：写完 bootweb 就没了，重启回不到本页，结束后到「bootweb 与 env」页重刷。';
 $('wbwLine').hidden=false;
 log('检查整片备份：bootweb 窗口无内容，写完会清掉 bootweb');}
else $('wsum').textContent=head+'点「一键刷写整片」按原厂表顺序写回。';
buttons();}
const NO_WRITE='当前固件没有擦写回调（验证/未适配构建）';

/* A whole-flash dump is a picture of the VENDOR 14-partition table (that is
 * what the factory tool dumps, and what the offsets in the file mean). On the
 * ZWRT table the same bytes land on ubiconcat0/kernel1/ubiconcat1, so offer it
 * only under the stock table: ZWRT restores per partition or rebuilds UBI. */
const tableNow=()=>tableId||runningTable();
/* Whole-flash page is fixed to the VENDOR table regardless of the left-hand
 * table picker: a factory dump's byte offsets are stock offsets. */
const wholeVisible=()=>!!state&&isSG();
/* The one thing that makes bootweb come back after a power cut. The offset is
 * a parameter: an image may live anywhere in the 4 MiB window, so bootcmd has
 * to name the copy that should boot. The read length is NOT fixed: the image
 * packer grows the uImage past 512 KiB when the binary needs it, so the chain
 * has to read exactly what a self-upgrade writes. The parsing/building lives in
 * core.js (Node-testable); these wrappers feed it the chosen image's size. */
const imgBytes=()=>{const f=$('upgfile').files[0];return f?f.size:0;};
const chainAt=a=>BWCore.chainText('',a,imgBytes());
const chainAddr=t=>BWCore.chainAddr(t);
const hasChain=(t,want)=>BWCore.hasChain(t,want,imgBytes());
const chainText=(cur,a)=>BWCore.chainText(cur,a,imgBytes());
const bootcmdMissing=()=>!!(state&&state.bootcmd&&state.bootcmd.checked&&!state.bootcmd.has_bootweb);
/* --- "others" and the bootweb window -------------------------------------
 * Both SG350H tables put "others" at 0x04200000 and bootweb at 0x04300000, so
 * the window sits 1 MiB into the partition and is 4 MiB long. The partition is
 * raw-addressed, so the only shapes a file may take are padbad (exactly the
 * partition size) or oob -- both place bytes at fixed offsets, which is what
 * lets the page look at the exact bytes that will land on 0x4300000 BEFORE
 * anything is written.
 * Why it matters: writing a dump whose window is empty erases bootweb and puts
 * nothing back. This page keeps working (it runs from RAM at 0x93000000), but
 * the next power-on has nothing to load, and a bootcmd still pointing at
 * 0x4300000 stops the unit dead. So: say it, point at the bootweb upgrade
 * section, and offer the bootcmd restore in the same operation. */
const BOOTWEB_WIN=0x400000, BOOTWEB_AT=0x4300000, ENV_SIZE=0x80000;
/* rel is the window's byte offset inside the image: 0x100000 for a
 * partition-sized dump, 0x4300000 for a whole-flash dump (absolute offsets). */
async function bootwebScan(file,rel,stride){const g=geom(),w=BWCore.windowSlice(rel,stride,g.page,file.size,BOOTWEB_WIN);
if(!w)return 'touch';        /* the write stops before the window */
const buf=new Uint8Array(await file.slice(w.start,w.start+w.len).arrayBuffer());
return BWCore.blankBytes(buf,stride,g.page)?'blank':'content';}
async function scanOthers(c,file){if(!c.bw)return 'touch';
const g=geom(),k=c.kind||{},mode=c.mode.value||k.mode;
const stride=(mode==='oob'&&k.stride)?k.stride:g.page;
let r='touch';try{r=await bootwebScan(file,BOOTWEB_AT-c.p.offset,stride);}catch(e){return 'touch';}
const was=c.bwBlank;c.bwBlank=r==='blank';c.bw.hidden=!c.bwBlank;
if(c.bwBlank){c.bwLine.textContent='镜像在 bootweb 窗口（0x4300000–0x4700000）里没有内容：刷写会把 bootweb 刷掉。本页不受影响（服务跑在 RAM 里），重启后回不到这里，到左侧「bootweb 与 env」页重刷一次即可。';
 if(!was)log('检查 '+c.p.name+'：bootweb 窗口（0x4300000–0x4700000）无内容——写入会清掉 bootweb，可在「bootweb 与 env」页重刷，或勾选「同时恢复 bootcmd」');}
return r;}
/* What "恢复 bootcmd" writes: the vendor default command, always. On ZWRT the
 * kernel0 slot was wiped by the UBI conversion, and zxboot falls through to
 * kernel1 on its own ("kernel0 is not valid, switch to kernel1"), so an
 * explicit "mtd read kernel1 ...; bootm" chain is never required -- and a
 * hand-built chain can go stale, while zxboot always follows the live slot.
 * Chaining is an opt-in extra (keep the recovery page reachable); this button
 * is the way back to the plain default. */
async function systemBootcmd(){let cur='';
try{const r=await fetch('/api/bootcmd',{cache:'no-store'});const v=await r.json();
 if(r.ok)cur=(v.bootcmd||'').trim();}catch(e){}
return {text:'zxboot',cur:cur};}
async function restoreBootcmd(){const v=await systemBootcmd();
if(v.text===v.cur)return log('bootcmd 已经是系统启动命令，未改动：'+v.cur);
try{await post('/api/bootcmd',v.text);log('bootcmd 已恢复为系统启动命令：'+v.text);await loadBootcmd();}
catch(e){log('恢复 bootcmd 失败（bootweb 已经清掉，重启前请手动处理）：'+e.message);}}
/* Runs right before the write: re-checks the file (cardPick may never have run,
 * e.g. a forced mode) and puts the choice in front of the operator once. */
async function othersGuard(c,file,rel,stride){const r=await bootwebScan(file,rel,stride);
c.bwBlank=r==='blank';if(c.bw)c.bw.hidden=!c.bwBlank;
if(r!=='blank')return false;
const want=!!(c.bwBox&&c.bwBox.checked);
const text=want?(await systemBootcmd()).text:'';
if(!confirm('检查：'+c.p.name+' 镜像在 bootweb 窗口（0x4300000–0x4700000）里没有内容。\n\n写入会擦掉 bootweb。本页仍能继续操作（服务在 RAM 里运行），但重启后回不到这里：到左侧「bootweb 与 env」页重刷一次即可。\n\n'+
 (want?('已勾选「恢复 bootcmd」：写入后把 bootcmd 改成\n'+text+'\n重启直接启动系统，不再回到本页。')
     :'未勾选「恢复 bootcmd」：bootcmd 保持原样，重启会去加载空的 0x4300000——必须先重刷 bootweb。')+
 '\n\n确认写入？'))throw Error('已取消：未写入任何块');
return true;}
function buttons(){const ready=state&&state.state==='ready';const canUpg=state&&state.can_upgrade&&isSG();
$('readyWarn').hidden=!ready;$('dropReady').disabled=sending;
/* READY is validated but unwritten: it can be superseded by a new job, so
 * treat it as startable. The device discards it when the new request lands. */
const startable=state&&['idle','ready','success','failed'].includes(state.state);
$('cards').classList.toggle('hidden',!cards.length);
$('restoreWholeBtn').disabled=sending||!startable||!whole;
$('wholeNote').textContent=wholeNow||(whole?'已识别：按原厂表顺序写回（boot 分区默认跳过）':'选好文件后按钮才可用');
/* The package writer is locked on this board (WRITE builds), and the vendor
 * table now has the whole-dump button instead -- so those two sections are
 * only shown to the other models that still use them. */
$('pkg1').hidden=$('pkg2').hidden=!!isSG();
$('upload').disabled=sending||!startable;$('cancel').disabled=sending||!state||!['ready','failed','receiving'].includes(state.state);$('confirmation').classList.toggle('hidden',!ready);$('confirm').disabled=!ready||!state.can_confirm||$('board').value.trim().toLowerCase()!==model().trim().toLowerCase()||!$('agree').checked;$('reboot').disabled=sending||!state||!state.can_reboot;$('boot').disabled=sending||!state||['receiving','queued','writing'].includes(state.state);
$('upgrade').disabled=sending||!canUpg||!$('upgfile').files[0]||!!upgradeTarget().error;
$('upgNote').textContent=!isSG()?'':(!state||!state.can_upgrade?NO_WRITE:'');
$('advBox').hidden=!(isSG()&&tableNow()==='zwrt');
/* First state that names a table decides where the page lands (ZWRT -> system
 * page); the order flips with it, and both are idempotent afterwards. */
pickDefaultView();navOrder();
$('restoreSel').classList.toggle('hidden',!isSG()||view!=='parts');$('viewWhole').classList.toggle('hidden',!isSG()||view!=='whole');$('viewSys').classList.toggle('hidden',!isSG()||view!=='sys');$('viewRam').classList.toggle('hidden',!isSG()||view!=='ramboot');$('viewTools').classList.toggle('hidden',!isSG()||view!=='tools');$('viewDiag').classList.toggle('hidden',!isSG()||view!=='diag');
/* Both install cards need the real write path; on a READ-ONLY build the
 * buttons stay greyed out instead of failing after the upload. */
{const canSys=!!(state&&state.can_whole_write)&&startable&&!sending;
 $('sysRamGo').disabled=!canSys||!$('sysRamFile').files[0]||!!(sysPick.ram&&sysPick.ram.error);
 /* RAM boot needs the device adapter (do_bootm); the read-only/demo build has
  * none, so it is gated by the same write-capability flag. */
 $('sysRamBootGo').disabled=!canSys||!$('sysRamBootFile').files[0]||!!(sysPick.ramboot&&sysPick.ramboot.error);
 $('sysFullGo').disabled=!canSys||!$('sysFullFile').files[0]||!!(sysPick.full&&sysPick.full.error);
 /* 清空配置 takes no file: it is available whenever the overlay can be
  * written at all, and never while another job is in flight. */
 $('sysClrGo').disabled=!canSys||!state.can_ubi;
 if(!isSG()){$('sysRamGo').disabled=$('sysRamBootGo').disabled=$('sysFullGo').disabled=$('sysClrGo').disabled=true;}
 /* A build without write callbacks must say why the buttons are grey. */
 if(isSG()&&state&&!state.can_whole_write){
  if(!sysPick.ram)$('sysRamNote').textContent=NO_WRITE;
  if(!sysPick.full)$('sysFullNote').textContent=NO_WRITE;
  $('sysClrNote').textContent=NO_WRITE;}
 else if(isSG())$('sysClrNote').textContent=state&&state.ubi_cleared?'上次释放 '+state.ubi_cleared+' 个块':'';}
/* The device layout can change under us (a restore reboots into another
 * table), so re-check the whole-flash page here too. */
$('vWhole').classList.toggle('hidden',!wholeAvail());if(view==='whole'&&!wholeAvail())showView('parts');
/* U-Boot whole-flash tick is greyed out unless THIS build lifted the lock.
 * Mode 1 leaves the BTL block 0x0..0x20000 protected, so say so instead of
 * promising a full boot rewrite the device would refuse. */
const canUboot=!!(state&&state.can_uboot_write);
const ubootMode=(state&&state.uboot_write_mode)|0;
$('ubootNote').textContent=ubootMode===1
 ?'同时写入 boot 分区（0x20000 以上；BTL 0x0–0x20000 仍锁死，写坏可用 TTL 救回）'
 :'同时写入 boot 分区（0x0–0x200000：BTL + U-Boot + env，写坏只能串口救砖）';
$('includeUboot').disabled=!canUboot;
if(!canUboot)$('includeUboot').checked=false;
$('ubootLine').classList.toggle('dim',!canUboot);
$('side').classList.toggle('hidden',!isSG());$('shell').classList.toggle('single',!isSG());
$('bootcmdWrite').disabled=sending||!state||!state.can_env;
$('envTextWrite').disabled=sending||!state||!state.can_env;
const ef=$('envfile').files[0];$('envWrite').disabled=sending||!state||!state.can_env||!ef||ef.size!==ENV_SIZE;
for(const c of cards){const lock=c.el.classList.contains('locked');
 c.btn.disabled=sending||!startable||(!lock&&!c.file.files[0]);}}
function render(v){const changed=!state||state.state!==v.state;state=v;token=v.token;if(v.upload_capacity)maxUpload=v.upload_capacity;document.title=model()+' 恢复';$('title').textContent=model()+' 轻量恢复';$('boardName').textContent=model();$('notice').textContent=v.notice;$('notice').hidden=!v.notice;
if(isSG()&&!tables&&!tableTried)loadTables().then(()=>{drawParts(true);detectWhole();});
if(isSG()&&!envTried){envTried=true;loadBootcmd();}
/* Device-side check (boot + after every bootcmd write and upgrade): a bootcmd
 * without the 0x4300000/0x93000000 pair means the next power-on skips this
 * page entirely. Offer the one-click fix, and say it once in the log. */
{const miss=bootcmdMissing();
 $('bootcmdWarn').hidden=!miss;
 if(miss&&!missLogged){missLogged=true;log('bootcmd 缺少启动本页的命令：点「补上启动命令」自动把 '+chainAt(upgAddrNow())+' 接到原命令前面');}}
const ip=v.device_ip||'',pc=ip?ip.replace(/\.(\d+)$/,(m,o)=>'.'+(+o===2?3:2)):'192.168.1.3';
$('addr').textContent=ip?ip+(v.device_port&&v.device_port!==80?':'+v.device_port:''):'未知';
$('here').textContent=location.host;$('pcip').textContent=pc;
$('limit').textContent=(v.max_squashfs_package?mb(v.max_squashfs_package)+' MiB（squashfs / 预构建 UBI）':'120 MiB');
$('device').textContent='型号：'+model()+'\n版本：'+(v.version||'未知')+'\n板型标识：'+v.board+'\n基底：'+v.base+'\n分区布局：'+v.layout+layoutNote(v)+'\n运行方式：'+v.mode+'\n进入方式：'+(v.entry==='reset-key'?'Reset 按键（按住 3 秒）':v.entry==='recover'?'HTTP /recover':v.entry==='serve'?'serve 参数':'未知')+'\n环境变量：'+(!v.env||!v.env.known?'不可用':(v.env.needs_repair?'CRC 异常（不会自动修复）':'CRC 正常')+(v.env.ethaddr?' · MAC '+v.env.ethaddr:''));
/* One-line summary in the heading keeps the device card short; the full dump
 * is one click away. The two action buttons now live in the sidebar. */
$('devBrief').textContent=model()+' · '+(v.version||'未知')+' · '+v.layout+layoutNote(v);
refreshFollowLabel();drawParts();autoCheck();
/* No global status pill: every operation reports on its own line -- the
 * partition cards on the progress line under their button, bootweb and UBI on
 * the note next to theirs. Only failures still go to the log. */
const line=(states[v.state]||v.state)+(v.error?'：'+v.error:'');
if(v.result){$('summary').textContent='类型：'+v.result.kind+'\n包 SHA256：'+v.result.sha256+'\n'+v.result.writes.map(s=>s.name+'：'+s.length+' 字节 / 容量 '+s.capacity+' 字节\nSHA256 '+s.sha256).join('\n');}else $('summary').textContent='尚未取得通过校验的包';
if(changed&&(v.state==='failed'||v.state==='cancelled'))log(line);
if(v.phase&&v.phase!==lastPhase){lastPhase=v.phase;
 if(v.phase==='ubi-clear-done')log('overlay 已清空：释放 '+(v.ubi_cleared||0)+' 个块；重启后配置恢复默认');
 else if(v.phase==='ubi-clear-failed')log('清空 overlay 失败：'+(v.error||'见状态'));
 else if(v.phase==='upgrade-done'){log('bootweb 已写入 0x4300000 并回读校验');
  if(autoFix&&bootcmdMissing())autoFixBootcmd();
  else if(bootcmdMissing())log('注意：bootcmd 里还没有加载它的命令，当前这次能进本页只是因为它还在运行——重启前请点「补上启动命令」，或勾选「升级后自动检查并补上」');
  else if(v.bootcmd&&v.bootcmd.checked)log('bootcmd 已包含启动命令：重启后仍会进入本页');}}
if(changed&&v.restore){
 const r=v.restore;
 if(r.skipped)log('本分区有 '+r.skipped+' 个坏块：不擦不写，'+(r.mode==='skipbad'?'紧凑写自动跳过，数据顺延到后面的好块':'镜像在该处为 0xFF，原位跳过、其余块按原偏移写入'));
 warnTruncated(r.partition,r);}
buttons();
/* Last, so it wins over the availability hint buttons() just wrote. */
/* Last, so it wins over the availability hint buttons() just wrote. The
 * failure branch must echo the device's own words: "not enough good blocks"
 * and "bad-block query failed" are different faults that used to read the
 * same, and only one of them is about the address. */
if(/^upgrade/.test(v.phase)){
 if(v.phase==='upgrade-done')$('upgNote').textContent='已写入并回读校验';
 else if(v.phase==='upgrade-failed'){
  const e=v.error||'未记录原因';
  $('upgNote').textContent=/good blocks/.test(e)?'好块不够：换一个更靠前的地址，或换更小的镜像（'+e+'）':'写入失败：'+e;}
 else $('upgNote').textContent='写入中 '+pctOf(v)+'%（请勿断电）';}
}
async function refresh(){if(polling)return;polling=true;try{const r=await fetch('/api/state',{cache:'no-store'});if(!r.ok)throw Error('HTTP '+r.status);render(await r.json());}catch(e){const writing=state&&state.state==='writing';$('notice').textContent=writing?'擦写进行中，连接暂时不可用（请勿断电，页面会自动重连）':'连接中断：'+e.message+'。不会自动重试写入';$('notice').hidden=false;$('upload').disabled=$('confirm').disabled=$('reboot').disabled=true;}finally{polling=false;}}
/* Advanced upgrade target: 128 KiB aligned, whole image must fit inside the
 * 4 MiB bootweb window. The device repeats these checks; the page checks too
 * so a typo never reaches flash. Default 0x4300000 is what bootcmd loads.
 * The upper bound DEPENDS ON THE CHOSEN IMAGE: 4 MiB end minus the blocks the
 * image occupies, so the tail of the image never crosses 0x4700000. Until a
 * file is chosen there is no meaningful bound, and the field is greyed out
 * unless the page-level advanced switch is on. */
const UPG_START=0x4300000,UPG_END=0x4700000,UPG_BLOCK=0x20000,UPG_HDR=64;
/* "4300000" and "0x4300000" are the same address: the prefix is optional so
 * nobody has to type it twice. */
function upgAddrParse(t){t=(''+t).trim().replace(/^0[xX]/,'');
 return /^[0-9a-fA-F]+$/.test(t)?Number.parseInt(t,16):null;}
/* Snap UP, not down: an address inside a block still erases that whole block,
 * so 0x4300001 means "the block after 0x4300000", i.e. 0x4320000. */
function upgAddrSnap(a){return Math.ceil(a/UPG_BLOCK)*UPG_BLOCK;}
/* One place decides the address that is really written, plus why it differs
 * from the box: bad hex, below the floor, above the image-bound ceiling, or
 * off the 128 KiB boundary. */
let addrWhy='';
function upgAddrChk(){const a=upgAddrParse($('upgAddr').value),max=upgMaxAddr();
 if(a===null)return[UPG_START,'不是十六进制'];
 if(a<UPG_START)return[UPG_START,'低于下限'];
 const s=upgAddrSnap(a),cap=max===null?UPG_END-0x80000:max;   /* 512 KiB 镜像 */
 if(s>cap)return[cap,'超过上限'];
 return[s,a%UPG_BLOCK?'未对齐':''];}
function upgAddrNow(){return $('upgAdv').checked?upgAddrChk()[0]:UPG_START;}
function upgMaxAddr(){const f=$('upgfile').files[0];if(!f)return null;
 const payload=f.size-UPG_HDR;if(payload<1)return null;
 const blocks=Math.ceil(payload/UPG_BLOCK);
 return UPG_END-blocks*UPG_BLOCK;}
function upgradeTarget(){
 if(!$('upgAdv').checked)return {path:'/api/upgrade',addr:UPG_START};
 const max=upgMaxAddr();if(max===null)return {error:'请先选择 bootweb 镜像，才能确定可写地址上限'};
 const raw=upgAddrParse($('upgAddr').value);
 if(raw===null)return {error:'地址要写成十六进制，如 4300000'};
 const addr=upgAddrChk()[0];   /* 未对齐向上取块、越界夹到上限，都由这里定 */
 return {path:'/api/upgrade/'+addr,addr:addr};}
function upgAddrRefresh(){const max=upgMaxAddr();let t=max===null?'上限选好文件后计算':'上限 '+hex(max);
 if($('upgAdv').checked){const[v,why]=upgAddrChk();
  if(why)t+='；'+why+'，按 '+hex(v)+' 写入';else if(addrWhy)t+='；'+addrWhy;}
 $('upgAddrHint').textContent=t;}
/* Leaving the field rewrites it to the block it really targets (the 0x is a
 * fixed prefix outside the input, so only bare hex is edited here), which
 * keeps what is shown equal to what is sent. */
function upgAddrFix(){if(!$('upgAdv').checked)return;
 const[v,why]=upgAddrChk();
 addrWhy=why?why+'，已改为 '+hex(v):'';
 if($('upgAddr').value.trim()!==v.toString(16))$('upgAddr').value=v.toString(16);
 upgAddrRefresh();buttons();}
$('board').oninput=buttons;$('agree').onchange=buttons;
$('upgfile').onchange=()=>{upgAddrFix();buttons();};
/* The field is always on screen; only the advanced switch makes it editable
 * (and only then does the parenthetical about the bound mean anything). */
$('upgAdv').onchange=()=>{const on=$('upgAdv').checked;
 addrWhy='';if(!on)$('upgAddr').value='4300000';   /* the non-advanced target is always 0x4300000 */
 $('upgAddrLbl').hidden=!on;$('upgAddr').disabled=!on;$('envBox').hidden=!on;upgAddrRefresh();buttons();};
$('upgAddr').oninput=()=>{addrWhy='';upgAddrRefresh();buttons();};$('upgAddr').onchange=upgAddrFix;
$('ptable').onchange=()=>{tableId=$('ptable').value;
/* Switching back to "follow device" lands on that table's default page again
 * (ZWRT -> system, vendor -> partitions), the same rule as the first load. */
if(!tableId)viewPicked=false;
showView(view);drawParts(true);detectWhole();
/* The slot a RAM image lands in follows the table (kernel0 vs kernel1), so a
 * picked file has to be re-described instead of keeping stale text. */
if($('sysRamFile').files[0])sysCheck('ram');if($('sysFullFile').files[0])sysCheck('full');buttons();};
/* --- 系统刷写：两个入口，一个写入器 ----------------------------------------
 * 设备本来就靠包本身区分两条路，页面只负责把意图先分开，免得点错把 211 MiB
 * 擦掉：
 *   ram  = 带 ZTE 头、没有 squashfs 根的槽镜像 -> 只写启动槽，ubi0 一个字节
 *          都不动。原厂表写 kernel0（BootImageNum=0 时 zxboot 先起它），ZWRT
 *          表写 kernel1。
 *   full = 带根的单槽包或原厂 sysupgrade.bin -> 一律按 ZWRT 布局写：卷表健康
 *          且新固件放得下就只换 rootfs 卷、释放用过的 overlay 块，否则整片
 *          重建；勾选「强制擦除重建」时不做判断，永远整片重建。启动槽最后写。
 *   清空配置 = 不换固件，只丢掉 overlay 卷里映射过的块（factoryreset 等价）。 */
const SYS_CARDS={ram:{file:'sysRamFile',go:'sysRamGo',note:'sysRamNote',row:'sysRamRow',bar:'sysRamBar',st:'sysRamSt'},
                 full:{file:'sysFullFile',go:'sysFullGo',note:'sysFullNote',row:'sysFullRow',bar:'sysFullBar',st:'sysFullSt'},
                 clear:{row:'sysClrRow',bar:'sysClrBar',st:'sysClrSt'},
                 ramboot:{file:'sysRamBootFile',go:'sysRamBootGo',note:'sysRamBootNote',row:'sysRamBootRow',bar:'sysRamBootBar',st:'sysRamBootSt'}};
const sysPick={ram:null,full:null,ramboot:null};
const SYS_PHASE={'ubi-scan':'扫描坏块','ubi-rebuild':'重建 UBI（整片擦写）',
                 'ubi-wipe':'清空 overlay（只擦用过的块）',
                 'ubi-clear':'清空 overlay（只擦用过的块）',
                 'ubi':'写 UBI','kernel':'写启动槽','complete':'完成','upgrade-done':'完成','upgrade-failed':'失败'};
/* Only the 512-byte ZTE header is read: @88 is the FIT length, @92 its offset
 * (480), @84 the whole slot image length, @100/@108 the optional squashfs
 * root. A root length of 0 is exactly what makes the device treat the package
 * as a RAM system. */
async function slotInfo(file){
 if(file.size<512)return null;
 const b=new Uint8Array(await file.slice(0,512).arrayBuffer());
 const be=o=>((b[o]<<24)|(b[o+1]<<16)|(b[o+2]<<8)|b[o+3])>>>0;
 const le=o=>(b[o]|(b[o+1]<<8)|(b[o+2]<<16)|(b[o+3]<<24))>>>0;
 if(be(0)!==0x99999999)return null;
 return {foff:le(92),fsz:le(88),slot:le(84),roff:le(100),rsz:le(108),tot:le(104)};
}
/* RAM boot takes the raw .itb (FIT magic at offset 0, no ZTE container) because
 * nothing is written to flash. Only the totalsize is read here; the device
 * re-checks the whole FIT before it jumps. */
async function fitInfo(file){
 if(file.size<8)return null;
 const b=new Uint8Array(await file.slice(0,8).arrayBuffer());
 const be=o=>((b[o]<<24)|(b[o+1]<<16)|(b[o+2]<<8)|b[o+3])>>>0;
 if(be(0)!==0xd00dfeed)return null;
 return {tot:be(4)};
}
function sysProg(kind,pct,txt){
 const ids=SYS_CARDS[kind],row=$(ids.row),bar=$(ids.bar),st=$(ids.st);
 if(pct===0&&!/完成/.test(txt||''))$('win').hidden=true;   /* a new write replaces the old success banner */
 row.hidden=false;if(pct!=null)bar.value=Math.max(0,Math.min(100,Math.round(pct)));
 st.textContent=txt||'';st.className=/失败|超时|取消|中断/.test(txt||'')?'bad':'hint';}
async function sysCheck(kind){
 const ids=SYS_CARDS[kind],f=$(ids.file).files[0],note=$(ids.note),slot=tableNow()==='stock'?'kernel0':'kernel1';
 note.className='hint';note.textContent='';
 if(!f){sysPick[kind]=null;buttons();return;}
 const size=(f.size/1048576).toFixed(1)+' MiB';
 let info=null;try{info=await slotInfo(f);}catch(e){info=null;}
 let fit=null;if(kind==='ram'||kind==='ramboot'){try{fit=await fitInfo(f);}catch(e){fit=null;}}
 let text='',bad=false;
 if(f.size>maxUpload){text=f.name+' · '+size+'，超过单包上限 '+mb(maxUpload)+' MiB';bad=true;}
 else if(kind==='ramboot'){
  if(fit&&fit.tot===f.size){text=f.name+' · '+size+' → 裸 FIT（无 ZTE 头），只在内存里引导 '+mb(fit.tot)+'，不写 Flash、掉电回原系统';}
  else if(fit){text=f.name+' · '+size+'：FIT 头写的总长是 '+mb(fit.tot)+'，与文件大小不一致（截断或尾部多了东西）';bad=true;}
  else if(!info){text=f.name+' · '+size+'：既不是裸 FIT（.itb，FIT 魔数在开头），也不是带 480 B ZTE 头的槽镜像';bad=true;}
  else if(info.rsz){text=f.name+' · '+size+'：这个包带 squashfs 根（'+(info.rsz/1048576).toFixed(1)+' MiB），不适合内存引导，请用「刷正式系统」';bad=true;}
  else {text=f.name+' · '+size+' → 只在内存里引导 FIT（'+(info.fsz/1048576).toFixed(1)+' MiB），不写 Flash、掉电回原系统';}
 }else if(kind==='ram'){
  if(fit&&fit.tot===f.size){text=f.name+' · '+size+' → 裸 FIT，写槽时自动补 480 B ZTE 头 → 只写 '+slot+'，UBI 与 overlay 不动';}
  else if(fit){text=f.name+' · '+size+'：FIT 头写的总长是 '+mb(fit.tot)+'，与文件大小不一致（截断或尾部多了东西）';bad=true;}
  else if(!info){text=f.name+' · '+size+'：既不是裸 FIT（.itb，FIT 魔数在开头），也不是带 480 B ZTE 头的槽镜像';bad=true;}
  else if(info.rsz){text=f.name+' · '+size+'：这个包带 squashfs 根（'+(info.rsz/1048576).toFixed(1)+' MiB），会重写 UBI，请用下面的「刷正式系统」';bad=true;}
  else {text=f.name+' · '+size+' → 只写 '+slot+'（FIT '+(info.fsz/1048576).toFixed(1)+' MiB），UBI 与 overlay 不动';}
 }else{
  if(info&&!info.rsz){text=f.name+' · '+size+'：这是内存系统镜像（不带根），不会建 UBI，请用上面的「刷临时内存系统」';bad=true;}
  else if(info){text=f.name+' · '+size+' → rootfs '+(info.rsz/1048576).toFixed(1)+' MiB 写进 ubi0 + kernel1 槽';}
  else {text=f.name+' · '+size+' → tar 包：root 成员写进 ubi0，kernel 成员写 kernel1 槽';}
 }
 sysPick[kind]=bad?{error:text}:{info};note.textContent=text;note.className=bad?'bad':'hint';buttons();}
async function waitSys(kind){
 for(let i=0;i<2400;i++){
  await new Promise(d=>setTimeout(d,500));
  let s=null;try{s=await (await fetch('/api/state',{cache:'no-store'})).json();}catch(e){continue;}
  render(s);if(s.state!=='writing'&&s.state!=='queued'&&s.state!=='validating')return s;
  const pct=s.total?100*s.done/s.total:0;
  sysProg(kind,pct,(SYS_PHASE[s.phase]||s.phase||'写入中')+(s.total?' '+Math.round(pct)+'%':''));}
 throw Error('等待写入完成超时，请刷新页面查看状态');}
/* 清空配置 only drops the overlay: no image, no volume table, no boot slot.
 * It is a separate card because "factoryreset" and "install a system" are
 * different intents -- offering it next to the file pickers would invite the
 * wrong one. */
const FORCE_ON='已勾选：先写 kernel1，再整片重建 ubi0（卷表 + rootfs + rootfs_data 都由同一套代码生成，擦 1688 块 / 211 MiB）并回读自检。1.4 起的 tar 包 rootfs 只在 UBI 里，这样最稳。';
const FORCE_OFF='默认不勾选：先检查卷表是否与本工具布局完全一致（static rootfs + dynamic rootfs_data、两份 layout、image_seq 一致）；一致才就地换 rootfs，不一致会自动整片重建，不会再复用 ubimkvol 建的 dynamic 卷表导致内核拒绝 attach。无 UBI 的单槽包只写 kernel1，不受此开关影响。';
function syncForce(){const on=!!($('sysForce')&&$('sysForce').checked),n=$('sysForceNote');if(!n)return;
 n.textContent=on?FORCE_ON:FORCE_OFF;n.className=on?'pd warning':'pd hint';}
function forceOn(){return !!($('sysForce')&&$('sysForce').checked);}
$('sysForce').onchange=syncForce;syncForce();
async function waitClear(){
 for(let i=0;i<2400;i++){
  await new Promise(d=>setTimeout(d,400));
  let s=null;try{s=await (await fetch('/api/state',{cache:'no-store'})).json();}catch(e){continue;}
  render(s);
  if(s.phase==='ubi-clear-failed')throw Error(s.error||'清空失败');
  if(s.phase==='ubi-clear-done')return s;
  const pct=s.total?100*s.done/s.total:0;
  sysProg('clear',pct,(SYS_PHASE[s.phase]||s.phase||'清空中')+' '+Math.round(pct)+'%');}
 throw Error('等待清空完成超时，请刷新页面查看状态');}
async function runClear(){
 if(!state||!state.can_ubi){sysProg('clear',null,NO_WRITE);return;}
 if(!confirm('清空配置（清 overlay）？\n\n只丢掉 rootfs_data 卷里已经映射过的块：rootfs、卷表、启动槽都不动，不重建 UBI。\n效果等于 factoryreset：配置、装过的软件包、/etc 改动全部回到默认，重启后由内核重建空 overlay。\n\n不可恢复，确认继续？'))return;
 sending=true;buttons();sysProg('clear',0,'清空中…');
 try{await post('/api/ubi-reset/overlay');
  const s=await waitClear();
  sysProg('clear',100,'完成：释放 '+(s.ubi_cleared||0)+' 个块，重启后是默认配置');
  log('overlay 已清空：释放 '+(s.ubi_cleared||0)+' 个块；重启后配置恢复默认');
  win('清空配置成功：已释放 '+(s.ubi_cleared||0)+' 个块，重启后恢复默认配置');
 }catch(e){sysProg('clear',null,e.message);log('清空 overlay 失败：'+e.message);}
 sending=false;buttons();refresh();}
async function runSys(kind){
 const ids=SYS_CARDS[kind],f=$(ids.file).files[0];
 if(!f)return log('请先选择镜像');
 if(sysPick[kind]&&sysPick[kind].error)return log(sysPick[kind].error);
 const force=kind==='full'&&forceOn();
 const path=kind==='full'?'/api/upload/zwrt'+(force?'/rebuild':''):(tableNow()==='stock'?'/api/upload/stock':'/api/upload/zwrt');
  const act=kind==='ram'?'无 UBI 单槽镜像：只写启动槽 '+(tableNow()==='stock'?'kernel0':'kernel1')+'，UBI 一个字节不动'
         :force?'有 UBI 的 sysupgrade 包：先写 kernel1，再整片重建 ubi0（卷表 + rootfs + rootfs_data 由同一套代码生成，擦 1688 块 / 211 MiB）并回读自检'
               :'有 UBI 的 sysupgrade 包：先写 kernel1，再按卷表兼容性就地换 rootfs 或自动整片重建，写完回读自检';
 if(!confirm('即将上传并写入：\n'+f.name+'（'+(f.size/1048576).toFixed(1)+' MiB）\n动作：'+act+'\n\n上传和校验完还要再确认一次才会擦写。继续？'))return;
 sending=true;buttons();sysProg(kind,0,'上传中…');
 try{
  const v=await uploadSlice(path,f,loaded=>sysProg(kind,100*loaded/f.size,'上传 '+((loaded/1048576).toFixed(1))+' / '+(f.size/1048576).toFixed(1)+' MiB'));
  if(v.state!=='ready')throw Error('设备没有给出可确认状态：'+(v.state||'')+(v.error?'（'+v.error+'）':''));
  const r=v.result||{},names=(r.writes||[]).map(w=>w.name).join(' + ');
  if(!confirm('校验通过。\n写入目标：'+names+'\n'+(force?'模式：强制擦除重建（不判断卷表，先擦 1688 块 / 211 MiB）\n':'')+'包 SHA256：'+r.sha256+'\n\n确认后开始擦写，擦除与回读校验需要数分钟，请勿断电。'))throw Error('已取消：没有擦除任何块');
  await post('/api/confirm',v.id+'\n'+r.sha256+'\n');
  sysProg(kind,0,'开始擦写…');
  const s=await waitSys(kind);
  if(s.state!=='success')throw Error(s.error||('状态 '+s.state));
  const bytes=((s.result&&s.result.writes)||[]).reduce((a,w)=>a+w.length,0);
  sysProg(kind,100,'完成：写 '+names+'（'+(bytes/1048576).toFixed(1)+' MiB），重启后验证');
  log('系统刷写完成：'+names+'；重启验证能否启动');
  win('刷写成功：'+names+' 共 '+(bytes/1048576).toFixed(1)+' MiB 已写入并回读校验通过，请重启设备验证');
 }catch(e){sysProg(kind,null,e.message);log('系统刷写失败：'+e.message);}
 sending=false;buttons();refresh();}
/* One-shot RAM boot: the device replies 202 then immediately hands control to
 * U-Boot's do_bootm, so this connection (and the whole page) goes away. There
 * is deliberately no completion poll -- a vanished page is the expected sign. */
async function runRamBoot(){
 const f=$('sysRamBootFile').files[0];
 if(!f)return log('请先选择内存引导镜像');
 if(sysPick.ramboot&&sysPick.ramboot.error)return log(sysPick.ramboot.error);
 if(!isSG())return log('内存引导仅支持 SG350H');
 if(!confirm('内存引导？\n\n'+f.name+'（'+(f.size/1048576).toFixed(1)+' MiB）\n\n'
   +'· 不写 Flash、不改 bootcmd、不动 UBI\n'
   +'· 校验通过后立即从内存跳进 Linux，本页将不再响应\n'
   +'· 断电或重启自动回到已安装系统\n\n继续？'))return;
 sending=true;buttons();sysProg('ramboot',0,'上传并校验中…');
 try{
  await uploadSlice('/api/ram-boot',f,loaded=>sysProg('ramboot',100*loaded/f.size,
    '上传 '+((loaded/1048576).toFixed(1))+' / '+(f.size/1048576).toFixed(1)+' MiB'));
  sysProg('ramboot',100,'已校验，正在从内存引导；页面即将断开');
  log('内存引导已接受：设备正在跳进 initramfs，稍后 SSH 到 192.168.1.1 验证；掉电即回原系统');
  win('内存引导已启动：本轮不写 Flash，重启或掉电回到原系统');
 }catch(e){sysProg('ramboot',null,e.message);log('内存引导失败：'+e.message);}
 sending=false;buttons();}
$('sysRamFile').onchange=()=>sysCheck('ram');
$('sysRamBootFile').onchange=()=>sysCheck('ramboot');
$('sysFullFile').onchange=()=>sysCheck('full');
$('sysRamGo').onclick=()=>runSys('ram');
$('sysRamBootGo').onclick=runRamBoot;
$('sysFullGo').onclick=()=>runSys('full');
$('sysClrGo').onclick=runClear;$('rpick').onclick=()=>$('rfile').click();
$('rfile').onchange=()=>{$('wbw').checked=false;$('wbwLine').hidden=true;detectWhole();};
function showFile(){const f=$('file').files[0];if(!f){$('uploadText').textContent='';$('uploadText').className='';return;}const bad=f.size<1536||f.size>maxUpload;$('uploadText').textContent=f.name+' · '+(f.size/1048576).toFixed(1)+' MiB'+(bad?'（超出上限 '+mb(maxUpload)+' MiB）':'');$('uploadText').className=bad?'bad':'good';buttons();}
$('file').onchange=showFile;
$('upload').onclick=()=>{const file=$('file').files[0];if(!file)return log('请先选择更新包');if(file.size<1536||file.size>maxUpload)return log('文件长度超出上限 '+mb(maxUpload)+' MiB');sending=true;buttons();const tgt=isSG()?(tableId||runningTable()):'';const upPath=tgt==='stock'?'/api/upload/stock':tgt==='zwrt'?'/api/upload/zwrt':'/api/upload';const x=new XMLHttpRequest();x.open('POST',upPath);x.setRequestHeader('X-Bootweb-Token',token);x.setRequestHeader('Content-Type','application/octet-stream');x.upload.onprogress=e=>{if(e.lengthComputable){$('up').value=100*e.loaded/e.total;$('uploadText').textContent=e.loaded+' / '+e.total+' 字节';}};x.onload=()=>{sending=false;try{const v=JSON.parse(x.responseText);if(x.status>=400)throw Error(v.error||'校验失败');render(v);log('完整上传与校验结束');}catch(e){log(e.message);refresh();}buttons();};x.onerror=()=>{sending=false;log('上传连接中断，不会执行或重试写入');refresh();};x.send(file);};
function uploadSlice(path,blob,onProgress){return new Promise((resolve,reject)=>{
const x=new XMLHttpRequest();x.open('POST',path);
x.setRequestHeader('X-Bootweb-Token',token);x.setRequestHeader('Content-Type','application/octet-stream');
if(onProgress)x.upload.onprogress=e=>{if(e.lengthComputable)onProgress(e.loaded);};
x.onload=()=>{let v={};try{v=JSON.parse(x.responseText);}catch(e){}if(x.status>=400)return reject(Error(v.error||('HTTP '+x.status)));resolve(v);};
x.onerror=()=>reject(Error('上传连接中断，不会自动重试写入'));x.send(blob);});}
/* One slice at a time: the device validates, then writes a single upload
 * buffer. Confirming here is what makes the chain possible -- the user asked
 * for it with one explicit click, and every slice still carries its own token,
 * size check and (for padbad) protected-block preflight on the device. */
async function confirmSlice(v){if(!v||v.state!=='ready'||!v.result)return v;
render(await post('/api/confirm',v.id+'\n'+v.result.sha256+'\n'));
for(let i=0;i<900;i++){let s=null;
await new Promise(done=>setTimeout(done,300));
try{s=await (await fetch('/api/state',{cache:'no-store'})).json();}catch(e){continue;}
render(s);if(s.state!=='writing'&&s.state!=='queued'&&s.state!=='validating')return s;}
throw Error('等待写入完成超时，请刷新页面查看状态');}
/* Per-card progress: the page issues one slice at a time, so the bytes the
 * device has accepted for THIS partition are its progress -- no extra protocol
 * needed. The line lives under that card's write button and nowhere else. */
function cardProg(c,pct,txt){if(!c||!c.bar)return;c.prow.hidden=false;
c.bar.value=Math.max(0,Math.min(100,Math.round(pct)));if(c.st)c.st.textContent=txt||'';}
async function runPlan(plan,file,prefix,card){const total=plan.reduce((a,q)=>a+q.imgLen,0);let sent=0;
cardProg(card,0,'准备写入 '+plan.length+' 个分片');
for(let i=0;i<plan.length;i++){const q=plan[i];
cardProg(card,100*sent/total,'写入 '+hex(q.offset)+' · 分片 '+(i+1)+'/'+plan.length);
const v=await uploadSlice('/api/upload/restore/'+(prefix||'')+q.name+'/'+q.mode+'/'+q.offset,file.slice(q.imgStart,q.imgStart+q.imgLen),loaded=>{
$('up').value=100*(sent+loaded)/total;$('uploadText').textContent=((sent+loaded)/1048576).toFixed(1)+' / '+(total/1048576).toFixed(1)+' MiB';
cardProg(card,100*(sent+loaded)/total,'上传 '+((sent+loaded)/1048576).toFixed(1)+' / '+(total/1048576).toFixed(1)+' MiB');});
sent+=q.imgLen;
const doneState=await confirmSlice(v);
log('已写 '+q.name+' '+hex(q.offset)+' + '+(q.len/1048576).toFixed(1)+' MiB（'+q.mode+'）'+(q.pad?'，末尾补 '+q.pad+' 字节 0xFF':'')+(doneState&&doneState.restore&&doneState.restore.skipped?'，跳过 '+doneState.restore.skipped+' 个坏块':''));
if(doneState&&doneState.state!=='success')throw Error(q.name+'：'+(doneState.error||('状态 '+doneState.state)));}
$('uploadText').textContent=(sent/1048576).toFixed(1)+' / '+(total/1048576).toFixed(1)+' MiB · 完成';
cardProg(card,100,'完成：写 '+(sent/1048576).toFixed(1)+' MiB');
log('恢复结束：共写入 '+(sent/1048576).toFixed(1)+' MiB');
win('分区刷写成功：共写入 '+(sent/1048576).toFixed(1)+' MiB，全部回读校验通过');}
/* Whole-flash slices via the absolute-address route. The device names the
 * target by flash address, so one request can cross partition boundaries; the
 * per-card progress follows the address currently being written, and the
 * header bar carries the total. */
async function runRawPlan(plan,file){const g=geom(),total=plan.reduce((a,q)=>a+q.imgLen,0);let sent=0;
for(let i=0;i<plan.length;i++){const q=plan[i];
 const mode=q.mode.replace('_pad','');
 wholeNow='整片写 '+(i+1)+'/'+plan.length+'：'+hex(q.addr);
 cardProg(cards.find(c=>q.addr>=c.p.offset&&q.addr<c.p.offset+c.p.size),0,
          '写入 '+hex(q.addr)+' · 分片 '+(i+1)+'/'+plan.length);
 const v=await uploadSlice('/api/upload/whole/'+hex(q.addr)+'/'+mode+
   (q.mode.endsWith('_pad')?'_pad':''),file.slice(q.imgStart,q.imgStart+q.imgLen),loaded=>{
 $('up').value=100*(sent+loaded)/total;
 $('uploadText').textContent=((sent+loaded)/1048576).toFixed(1)+' / '+(total/1048576).toFixed(1)+' MiB · 分片 '+(i+1)+'/'+plan.length;
 const at=q.addr+Math.min(q.len,Math.floor(loaded/(q.imgLen/q.len)/g.erase)*g.erase);
 const c=cards.find(c=>at>=c.p.offset&&at<c.p.offset+c.p.size);
 cardProg(c,100*(sent+loaded)/total,'整片写 '+hex(at)+' · '+(at/1048576).toFixed(1)+' MiB');});
 sent+=q.imgLen;
 const doneState=await confirmSlice(v);
 log('已写整片 '+hex(q.addr)+' + '+(q.len/1048576).toFixed(1)+' MiB（'+mode+'）'+
     (q.pad?'，末尾补 '+q.pad+' 字节 0xFF':'')+
     (doneState&&doneState.restore&&doneState.restore.skipped?'，跳过 '+doneState.restore.skipped+' 个坏块':''));
 if(doneState&&doneState.state!=='success')throw Error('整片 '+hex(q.addr)+'：'+(doneState.error||('状态 '+doneState.state)));}
$('uploadText').textContent=(sent/1048576).toFixed(1)+' / '+(total/1048576).toFixed(1)+' MiB · 完成';
log('整片写结束：共写入 '+(sent/1048576).toFixed(1)+' MiB');
win('整片写成功：共写入 '+(sent/1048576).toFixed(1)+' MiB，全部回读校验通过');}
/* Per-partition cards only take their OWN file. Whole-flash dumping moved to
 * the dedicated page, so a card never borrows the dump selected over there. */
async function restoreOne(c){const file=c.file&&c.file.files[0];
if(file)return restoreFile(c,file);
throw Error(c.p.name+' 没有镜像：请在该分区卡片里选择文件（整片写请到「整片写」页）');}
async function restoreFile(c,file){const p=c.p;
const g=geom(),cap=maxUpload;
const k=BWCore.fileKind(file.size,p,g,cap),pick=c.mode.value,mode=pick||k.mode;
/* A file that ends part-way into an erase block is normal for a custom
 * firmware; the tail block is erased and only the file bytes are programmed,
 * so the rest reads back 0xFF. Ask once, then mark the request(s) "_pad" --
 * the device refuses such a size without that explicit consent. */
const pad=(g.erase-file.size%g.erase)%g.erase;
const okPad=()=>!pad||confirm('检查：'+p.name+' 文件 '+file.size+' 字节，末尾差 '+pad+' 字节到 '+(g.erase/1024)+' KiB 整块边界。\n写入会擦除最后一块，只写文件内容，剩余 '+pad+' 字节保持 0xFF（等于补 0xFF）。\n确认继续？');
/* The mode may be forced, but only into a shape its own size rule accepts;
 * the device repeats every check. */
if(!mode)throw Error(k.note);
if(mode==='padbad'&&file.size!==p.size&&file.size+pad!==p.size)throw Error('padbad 备份必须与分区等大（'+p.size+' 字节），当前 '+file.size+' 字节'+(pad?'（补 '+pad+' 字节 0xFF 后仍差 '+(p.size-file.size-pad)+' 字节）':''));
if(mode==='oob'&&k.mode!=='oob')throw Error('该文件不是本芯片的整片 OOB（页数×('+g.page+'+'+BWCore.spares(g).join('/')+')）：'+k.note);
const prefix=(tableId&&tableId!==runningTable())?tableId+'/':'';
if(mode==='skipbad'){
 if(file.size>maxUpload)throw Error('紧凑（skipbad）备份 '+mb(file.size)+' MiB 超过单包上限，且紧凑写不能切片：请改用 padbad 或整片备份');
 if(file.size>p.size)throw Error('skipbad 备份不能大于分区');
 if(p.raw)throw Error(p.name+' 按固定偏移读，紧凑写会移动内容：请用 padbad');
 if(!okPad())throw Error('已取消：未写入任何块');
 $('uploadText').textContent='0 / '+file.size+' 字节';
 cardProg(c,0,'紧凑写入 0 / '+(file.size/1048576).toFixed(2)+' MiB');
 const v=await uploadSlice('/api/upload/restore/'+prefix+p.name+'/skipbad'+(pad?'_pad':''),file,loaded=>{$('up').value=100*loaded/file.size;$('uploadText').textContent=loaded+' / '+file.size+' 字节';cardProg(c,100*loaded/file.size,'紧凑写入 '+(loaded/1048576).toFixed(1)+' / '+(file.size/1048576).toFixed(1)+' MiB');});
 /* The device counted the partition's CURRENT bad blocks. When image + holes
  * no longer fit, the write stops at the partition end; say exactly how much
  * will be missing and let the user force it (the tail is often 0xFF). */
 const bad=(v.restore&&v.restore.bad)||0;
 if(bad*g.erase+file.size+pad>p.size){
  const over=(bad*g.erase+file.size+pad-p.size)/1024;
  if(!confirm('检查：'+p.name+' 现有 '+bad+' 个坏块（'+(bad*g.erase/1048576).toFixed(2)+' MiB），加紧凑镜像 '+(file.size/1048576).toFixed(2)+' MiB，超过分区 '+(p.size/1048576).toFixed(2)+' MiB 约 '+over.toFixed(0)+' KiB。\n继续写入会填到分区末尾即停，超出的尾部不会写入。\n仍要强行写入？')){
   await post('/api/cancel');throw Error('已取消：未写入任何块');}
  log('已确认强行写入：坏块 '+bad+' 个，预计尾部 '+((bad*g.erase+file.size+pad-p.size)/1024).toFixed(0)+' KiB 不写入');}
 const doneState=await confirmSlice(v);
 if(doneState&&doneState.state!=='success')throw Error(doneState.error||('状态 '+doneState.state));
 cardProg(c,100,'完成：写 '+(file.size/1048576).toFixed(1)+' MiB');
 log('恢复完成：'+p.name+'（skipbad）');return;}
const kind=mode==='oob'?{oob:k.oob,stride:k.stride}:{oob:0,stride:g.page};
if(mode!=='oob'&&!okPad())throw Error('已取消：未写入任何块');
const blank=p.name==='others'?await othersGuard(c,file,BOOTWEB_AT-p.offset,kind.stride):false;
/* A dump that covers a protected hole is not refused, it is cut: the hole is
 * skipped and only the rest lands. Say which bytes stay untouched and make the
 * user confirm before the first request. The classic case is a 2 MiB `boot`
 * backup on the "code" tier: the file's U-Boot body + env are written, the BTL
 * 0x0..0x20000 stays whatever THIS unit has -- restore another unit's dump and
 * the two halves may not belong together. */
const holes=BWCore.skippedRuns(p,file.size);
if(holes.length){
 const where=holes.map(h=>hex(h.offset)+'-'+hex(h.offset+h.size)).join('、');
 const kib=Math.round(holes.reduce((a,h)=>a+h.size,0)/1024);
 if(!confirm('检查：'+p.name+' 镜像里 '+where+'（'+kib+' KiB）落在受保护区。\n这段不会擦也不会写，保持设备原样；镜像里对应内容直接丢弃。\n（boot 分区就是这个情况：BTL 留原来的，U-Boot 主体和 env 用镜像里的。）\n镜像来自别的机器或别的 U-Boot 版本时，两半可能配不上，写坏了只能串口救。\n确认继续？'))
  throw Error('已取消：未写入任何块');
 log('跳过受保护区 '+where+'（'+kib+' KiB），文件里这段不写入');}
const plan=buildPlan([p],kind,false,file.size);
if(!plan.length)throw Error('该分区全部落在受保护区间，未写入');
await runPlan(plan,file,prefix,c);
if(blank&&c.bwBox&&c.bwBox.checked)await restoreBootcmd();}
async function writeCard(c){if(sending)return;
if(!(c.file&&c.file.files[0])&&!whole)return log('请先选择 '+c.p.name+' 的镜像');
sending=true;buttons();cardProg(c,0,'等待写入');
try{await restoreOne(c);}catch(e){cardProg(c,0,'失败：'+e.message);log('恢复停止：'+e.message);refresh();}
sending=false;buttons();refresh();}
/* Whole dump = the vendor table written in offset order. `env` is never a
 * separate write (it is boot's tail), and by default the whole boot partition
 * yields no slices at all. The bootweb window is checked first: this is the one
 * operation that always rewrites it, so the operator learns before the first
 * erase, not after the last one. */
/* Slice list for the whole-flash page: always the VENDOR table, `env` never a
 * separate write, and the WHOLE boot partition (0x0..0x200000: U-Boot code
 * 0x0..0x180000 + env 0x180000..0x200000) added back as one protected hole
 * UNLESS this build unlocked it and the operator ticked "include boot". env is
 * per-device data (MAC, mtdparts, bootcmd) and has its own read/write page, so
 * a whole dump no longer rewrites it by default. */
function wholeSliceParts(){const stock=tables&&tables.find(t=>t.id==='stock');
const src=stock?stock.partitions:tableParts();
const withUboot=!!(state&&state.can_uboot_write)&&$('includeUboot').checked;
return src.filter(p=>p.name!=='env').map(p=>{
 if(p.name!=='boot'||withUboot)return p;
 const pr=(p.protected||[]).slice();
 if(!pr.some(r=>r.offset===0&&r.size>=0x200000))pr.push({offset:0,size:0x200000});
 return Object.assign({},p,{protected:pr});});}
async function restoreWholeAll(){const file=$('rfile').files[0];
if(!wholeVisible())return log('整片写只适用于 SG350H');
if(!file||!whole)return log('请先选择整片备份文件');
if(state&&state.can_whole_write===false)return log('此设备未开放整片绝对地址写入');
const g=geom(),withUboot=!!(state&&state.can_uboot_write)&&$('includeUboot').checked;
/* The device route writes by ABSOLUTE address, so the dump is one contiguous
 * run cut only by the buffer -- not one request per partition. The floor is
 * exactly the tier's protected region, so a whole dump writes the same blocks
 * a single-partition restore would:
 *   locked (0)  -> 0x200000, the whole boot partition stays as it is
 *   code   (1)  -> 0x20000, BTL stays, U-Boot body + env come from the dump
 *   all    (2)  -> 0x0, BTL + U-Boot + env all rewritten
 * Unticked "include boot" always means 0x200000. */
const ubootMode=(state&&state.uboot_write_mode)|0;
const floor=withUboot?(ubootMode>=2?0:0x20000):0x200000;
const plan=BWCore.wholeRawPlan(g,maxUpload,file.size,whole.oob?whole.oob:0,floor);
if(!plan.length)return log('整片文件没有可写区间');
const blank=(await bootwebScan(file,BOOTWEB_AT,whole.oob?whole.stride:g.page))==='blank';
$('wbwLine').hidden=!blank;
const want=blank&&$('wbw').checked;
if(!confirm('一键刷写整片：按绝对地址从 '+hex(floor)+' 写起，共 '+plan.length+' 片（每片最多 '+(maxUpload/1048576).toFixed(0)+' MiB，带 OOB 时按线上字节计）。'+
 (withUboot?(ubootMode>=2?'含 boot 分区全部内容（BTL + U-Boot + env 都按镜像覆盖）':'含 boot 分区 0x20000 以上（U-Boot 主体 + env；BTL 0x0–0x20000 保持设备原样）'):
  'boot 分区（0x0–0x200000：BTL + U-Boot + env）除外，env 不写')+'。会覆盖 kernel0/kernel1/usercfg…plugin、parameter tags 与 VID 校准块（每机不同）。'+
 (blank?'\n\n备份里 bootweb 窗口是空的：写完 bootweb 就没了，重启回不到本页——结束后到「bootweb 与 env」页重刷。'+(want?'\n已勾选同时恢复 bootcmd。':'\n未勾选：若 bootcmd 指向 0x4300000，重启前必须先重刷 bootweb。'):'')+
 '\n\n任一片失败即停止，不回滚。确认继续？'))return;
sending=true;buttons();
try{await runRawPlan(plan,file);
 log('整片写结束：'+plan.length+' 片。'+(blank?'bootweb 已不在，重启前到「bootweb 与 env」页重刷。':''));
 if(want)await restoreBootcmd();}
catch(e){log('整片写停止：'+e.message+'（已完成的保持，未开始的未动）');}
wholeNow='';sending=false;buttons();refresh();}
$('restoreWholeBtn').onclick=restoreWholeAll;
async function loadBootcmd(){if(!isSG())return;
try{const r=await fetch('/api/bootcmd',{cache:'no-store'});const v=await r.json();
 if(!r.ok)throw Error(v.error||('HTTP '+r.status));
 $('bootcmd').value=v.bootcmd||'';
 syncBootcmdChoice(v.bootcmd||'');
 $('bootcmdNote').textContent=v.crc_ok?'CRC 正常':'CRC 异常：设备会拒绝写入，请先恢复 env 块';
 $('bootcmdNote').className='hint '+(v.crc_ok?'good':'bad');
 const e=(state&&state.env)||{};
 $('envInfo').textContent='env 块 '+hex(v.offset)+' · '+(v.size/1024)+' KiB · 4 字节 CRC 覆盖整块 · '+(v.crc_ok?'CRC 正常':'CRC 异常')+
  (e.ethaddr?' · MAC '+e.ethaddr:'')+' — 只改 bootcmd 用上面的编辑器；下面的文本写入是整块替换。';}
catch(e){$('bootcmdNote').textContent='读取失败：'+e.message;$('bootcmdNote').className='hint bad';}}
/* The env block is raw bytes, not a flash target the card list can write: a
 * 512 KiB block dump goes through the ordinary restore path with padbad, and
 * bootcmd keeps its own single-variable path above. */
$('envfile').onchange=()=>{const f=$('envfile').files[0];
$('envNote').textContent=f?f.name+' · '+f.size+' 字节'+(f.size===ENV_SIZE?'':'（必须整块 '+ENV_SIZE+' 字节）'):'';
$('envWrite').disabled=sending||!f||f.size!==ENV_SIZE;};
/* Reading the env block as text: the old button only re-ran the bootcmd
 * lookup, so every other variable (MAC, mtdparts, bootargs) stayed invisible.
 * /api/env/text streams the whole block, one key=value per line; the textarea
 * is the same text that /api/env/text accepts back, so read -> edit -> write
 * needs no file. */
async function envLoadText(){
 if(!state||!state.can_env){$('envTextNote').textContent=NO_WRITE;$('envTextNote').className='hint bad';return;}
 $('envTextNote').textContent='读取中…';$('envTextNote').className='hint';
 try{
  const r=await fetch('/api/env/text',{cache:'no-store'}),body=await r.text();
  if(!r.ok){let m='HTTP '+r.status;try{m=JSON.parse(body).error||m}catch(e){}throw Error(m);}
  $('envText').value=body.replace(/\n+$/,'\n');
  const n=body.split('\n').filter(x=>x.trim()).length;
  $('envTextNote').textContent=n+' 个变量 · '+body.length+' 字节';
  $('envTextNote').className='hint good';
 }catch(e){$('envTextNote').textContent='读取失败：'+e.message;$('envTextNote').className='hint bad';}
}
$('envRead').onclick=envLoadText;
$('envTextReload').onclick=envLoadText;
/* Export: the raw 512 KiB block as a download. Blocks that could not be read
 * are padded with 0xFF and counted in a response header -- report the count,
 * because a silently short backup is worse than a documented one. */
$('envExport').onclick=async()=>{
 $('envNote').textContent='导出中…';$('envNote').className='hint';
 try{
  const r=await fetch('/api/env/export',{cache:'no-store'});
  if(!r.ok)throw Error('HTTP '+r.status);
  const bad=+(r.headers.get('X-Bootweb-Env-Bad-Chunks')||0),blob=await r.blob();
  const stamp=new Date().toISOString().slice(0,19).replace(/[:T]/g,'-');
  const a=document.createElement('a');
  a.href=URL.createObjectURL(blob);a.download='env-0x180000-512K-'+stamp+'.bin';
  document.body.appendChild(a);a.click();a.remove();
  setTimeout(()=>URL.revokeObjectURL(a.href),10000);
  $('envNote').textContent=blob.size+' 字节已保存'+(bad?'（'+bad+' 块读失败，已按 FF 填充）':'');
  $('envNote').className='hint '+(bad?'bad':'good');
  log('env 已导出：'+blob.size+' 字节'+(bad?'，其中 '+bad+' 个 128 KiB 块读取失败':''));
 }catch(e){$('envNote').textContent='导出失败：'+e.message;$('envNote').className='hint bad';}
};
/* Writing the textarea back replaces every variable, so it asks once and says
 * what disappears. The device validates each line and the whole-image CRC
 * before the first erase, so a typo is a rejection, not a half-written block. */
$('envTextWrite').onclick=async()=>{
 const text=$('envText').value;
 if(!state||!state.can_env)return log(NO_WRITE);
 if(!text.trim())return($('envTextNote').textContent='文本框是空的，已取消（空 env 会丢掉 bootcmd）');
 if(!confirm('用文本框整块替换 env？\n\n不在文本里的变量会消失（MAC、mtdparts、bootargs 都会跟着变），写错可能导致无法自动进入系统。\n\n确认写入？'))return;
 sending=true;buttons();$('envTextNote').textContent='写入中…';$('envTextNote').className='hint';
 try{
  await post('/api/env/text',text);
  log('env 文本已写入并回读校验：'+text.split('\n').filter(x=>x.trim()).length+' 个变量');
  await envLoadText();await loadBootcmd();
  $('envTextNote').textContent='已写入并回读校验通过';$('envTextNote').className='hint good';
 }catch(e){$('envTextNote').textContent='写入失败：'+e.message;$('envTextNote').className='hint bad';}
 sending=false;buttons();refresh();
};
$('envWrite').onclick=async()=>{const f=$('envfile').files[0];if(!f||f.size!==ENV_SIZE)return log('env 镜像必须整块 512 KiB');
if(!confirm('写入 env 块（0x180000–0x200000，512 KiB）？\n\n整块按镜像覆盖：bootcmd、MAC、mtdparts 都变成镜像里的值，用别的机器的备份会把 MAC 一起改掉。\n\n确认写入？'))return;
sending=true;buttons();
try{const v=await uploadSlice('/api/upload/restore/env/padbad',f);const d=await confirmSlice(v);
if(d&&d.state!=='success')throw Error(d.error||('状态 '+d.state));
log('env 块已整块写入并回读校验');await loadBootcmd();}
catch(e){log('env 块写入失败：'+e.message);}
sending=false;buttons();refresh();};
$('bootcmdRead').onclick=loadBootcmd;
/* 下拉只填文本框，写入仍要点「写入 bootcmd」，误点不会碰 env。系统启动段
 * 固定 zxboot，页面不提供替代写法：zxboot 自己做 ZTE 头校验、双槽回退和
 * setenv bootargs；手写 mtd read + bootm 只是省掉 memmove，却丢掉这些步骤，
 * 换槽或换镜像后就会失效。唯一可选的是开机要不要先停在恢复页。 */
const BC_SYS='zxboot';
/* 设备上现有的系统段（不含本页链）。必须原样保留：只加本页入口，绝不能把
 * 别人的系统命令换成 zxboot。 */
let bcSysTail=BC_SYS;
function applyBootcmdChoice(){
 const en=$('bcEntry').value;
 $('bootcmd').value=(en?chainAt(upgAddrNow())+' ':'')+bcSysTail;
 const tail=bcSysTail===BC_SYS?'zxboot':(bcSysTail?'当前系统命令（原样保留）':'空（只有本页入口）');
 $('bcNote').textContent='已填入：'+(en?'本页入口 + ':'')+tail+'；点「写入 bootcmd」才生效。';}
$('bcEntry').onchange=applyBootcmdChoice;
/* 反解当前值：先摘掉本页那两段，剩下的整体作为系统段保存，不再拆解比对。 */
function syncBootcmdChoice(text){
 const segs=(text||'').trim().split(';').map(s=>s.trim()).filter(Boolean);
 const rest=[];let entry=false;
 for(let i=0;i<segs.length;i++){
  if(/^nand\s+read\s+0x93000000\b/i.test(segs[i])){
   entry=true;
   if(segs[i+1]&&/^bootm\s+0x93000000$/i.test(segs[i+1]))i++;
   continue;}
  rest.push(segs[i]);}
 bcSysTail=rest.join('; ');
 $('bcEntry').selectedIndex=entry?1:0;
 $('bcNote').textContent=(bcSysTail&&bcSysTail!==BC_SYS?'当前系统启动段是自定义命令，会原样保留；':'系统启动固定 zxboot，kernel0 坏了会自动切 kernel1；')+
  '这里只决定开机是否先进本页，点「写入 bootcmd」才生效。';}
/* One write path for both buttons: validate, confirm with the exact text, then
 * let the device rewrite the single variable and read the block back. */
async function writeBootcmd(text){const t=(text||'').trim();
if(!t)return log('bootcmd 不能为空');
if(!/^[\x20-\x7e]+$/.test(t))return log('bootcmd 只能是可见 ASCII 单行（不能换行）');
if(!confirm('写入 bootcmd？\n'+t+'\n\n只擦写 env 的首个好块（首块坏时写第二块），其他变量逐字节保留、整块回读校验；写错可能无法启动，需要整片备份或串口救援。'))return;
sending=true;buttons();
try{await post('/api/bootcmd',t);log('bootcmd 已写入并回读校验');await loadBootcmd();}
catch(e){log('写入失败：'+e.message);}
sending=false;buttons();refresh();}
$('bootcmdWrite').onclick=()=>writeBootcmd($('bootcmd').value);
/* The chain goes FIRST and the existing command stays as the fallback: that is
 * the same shape docs/INSTALL-SG350H.md uses for the serial procedure, so a
 * wrong/absent bootweb image still ends up booting the system. The current
 * value is re-read from the device, not taken from the textarea: the operator
 * may never have opened the editor, and a stale box would drop the vendor
 * command (zxboot) that the fallback depends on. */
$('bootcmdFix').onclick=async()=>{let cur='';
try{const r=await fetch('/api/bootcmd',{cache:'no-store'});const v=await r.json();
 if(!r.ok)throw Error(v.error||('HTTP '+r.status));
 cur=(v.bootcmd||'').trim();$('bootcmd').value=cur;}
catch(e){return log('读取当前 bootcmd 失败，未写入：'+e.message);}
if(hasChain(cur,upgAddrNow()))return log('当前 bootcmd 已经指向 '+hex(upgAddrNow())+'，无需修改');
const text=chainText(cur,upgAddrNow());
$('bootcmd').value=text;showView('tools');writeBootcmd(text);};
/* Opt-in auto-fix right after an upgrade: the fresh image can only be reached
 * on the NEXT boot if bootcmd loads it. Same read -> prepend chain -> write as
 * the manual button. The box is on by default, but writing env is the one
 * action that can still strand the unit, so the first time it actually fires in
 * this browser the exact text is shown and confirmed once; accepting remembers
 * it. Fail closed when the env block CRC is bad (the device would reject the
 * write anyway) or the current value cannot be read; never build the command
 * from a stale box. */
const ackKey='bootweb-bootcmd-autofix-ack';
function autofixAsk(text){try{if(localStorage.getItem(ackKey)==='1')return true;}catch(e){}
 const ok=confirm('自动补启动命令要写 env 的 bootcmd（「升级后自动检查并补上」默认勾选，本浏览器首次执行确认一次）：\n\n'+text+
  '\n\n只替换 bootcmd，其余变量逐字节保留；写错可能无法启动，仍需串口或整片备份。确认写入？');
 if(ok)try{localStorage.setItem(ackKey,'1');}catch(e){}
 return ok;}
async function autoFixBootcmd(){if(!autoFix||!isSG())return;
let cur='';
try{const r=await fetch('/api/bootcmd',{cache:'no-store'});const v=await r.json();
 if(!r.ok)throw Error(v.error||('HTTP '+r.status));
 if(!v.crc_ok)throw Error('env 块 CRC 异常：先整块恢复 env，不会自动写');
 cur=(v.bootcmd||'').trim();}
catch(e){return log('自动补启动命令失败，未写入：'+e.message);}
if(hasChain(cur,upgAddrNow()))return log('bootcmd 已指向 '+hex(upgAddrNow())+'，无需自动补');
const text=chainText(cur,upgAddrNow());
$('bootcmd').value=text;
if(!autofixAsk(text))return log('已跳过自动补启动命令：bootcmd 未改，重启前请手动补上或重刷 bootweb');
log('自动补启动命令：'+text);
await writeBootcmdRaw(text);}
/* Same validation as writeBootcmd but without confirm -- the opt-in already
 * authorized it. One write path only for both; the only difference is prompt. */
async function writeBootcmdRaw(text){const t=(text||'').trim();
if(!t)return log('bootcmd 不能为空');
if(!/^[\x20-\x7e]+$/.test(t))return log('bootcmd 只能是可见 ASCII 单行（不能换行）');
sending=true;buttons();
try{await post('/api/bootcmd',t);log('bootcmd 已自动写入并回读校验');await loadBootcmd();}
catch(e){log('自动写入失败：'+e.message);}
sending=false;buttons();refresh();}
$('confirm').onclick=async()=>{if(!state||state.state!=='ready')return;const id=state.id,digest=state.result.sha256;const ok=confirm('确认写入 '+state.result.kind+'？\nSHA256 '+digest+'\n请勿断电。');if(!ok)return;$('confirm').disabled=true;try{render(await post('/api/confirm',id+'\n'+digest+'\n'));}catch(e){log(e.message);refresh();}};
$('upgrade').onclick=async()=>{const f=$('upgfile').files[0];if(!f)return log('请先选择 bootweb 镜像（.img）');if(f.size>1024*1024+64)return log('镜像超过 1 MiB 上限');
const tgt=upgradeTarget();if(tgt.error)return log('写入地址无效：'+tgt.error);
if(tgt.addr!==UPG_START&&!confirm('高级模式：镜像将写到 '+hex(tgt.addr)+'，不是 bootcmd 当前加载的 0x4300000。\n窗口内坏块会自动跳过（紧凑写，与 nand_read_skip_bad 一致）。\n若勾选「升级后自动检查并补上」，升级完会把 bootcmd 指向 '+hex(tgt.addr)+'；不勾选则下次仍启动 0x4300000 的旧镜像。\n确认继续？'))return;
sending=true;buttons();try{const v=await post(tgt.path,await f.arrayBuffer());log('镜像校验通过（sha256='+v.sha256+'，目标 '+(v.target||hex(tgt.addr))+'），正在写入并回读校验；写坏需 TTL + tftp 恢复，请留意 phase 进度');}catch(e){log('升级失败：'+e.message);}sending=false;buttons();refresh();};
$('cancel').onclick=async()=>{try{$('board').value='';$('agree').checked=false;render(await post('/api/cancel'));}catch(e){log(e.message);}};
$('dropReady').onclick=async()=>{try{render(await post('/api/cancel'));log('已放弃未确认任务，未擦写任何 Flash');}catch(e){log(e.message);}};
$('boot').onclick=async()=>{if(!confirm('确认退出恢复模式，继续启动设备上已安装的系统？'))return;try{await post('/api/boot');log('已请求启动系统：本页将失去连接');}catch(e){log(e.message);}};
$('reboot').onclick=async()=>{if(!confirm('确认重启？重启后须检查系统与 U-Boot，才算完成升级验证。'))return;try{await post('/api/reboot');log('已请求重启');}catch(e){log(e.message);}};
$('devHead').onclick=()=>{const pre=$('device'),open=pre.hidden;pre.hidden=!open;$('devCaret').textContent=open?'▾':'▸';};
let timer=null;function schedule(){clearTimeout(timer);const busy=sending||(state&&state.state==='writing');timer=setTimeout(()=>{if(!document.hidden)refresh();schedule();},busy?4000:1500);}
showView(view);refresh();schedule();document.addEventListener('visibilitychange',()=>{if(!document.hidden)refresh();});
