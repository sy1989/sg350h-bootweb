'use strict';
const $=id=>document.getElementById(id);let state=null,token='',sending=false,polling=false,maxUpload=120*1024*1024;
const models={'skyworth_sk-d840n':'SK-D840N','zte_f7005mv3':'F7005MV3','star_sg350h':'SG350H'};
const model=()=>state&&(state.model||models[state.board]||state.board)||'设备';
const themeKey='bootweb-theme';
function applyTheme(mode){const dark=mode==='dark'||(mode!=='light'&&!matchMedia('(prefers-color-scheme: light)').matches);document.documentElement.dataset.theme=dark?'dark':'light';$('theme').textContent=dark?'亮色':'暗色';}
let savedTheme=null;try{savedTheme=localStorage.getItem(themeKey);}catch(e){}
applyTheme(savedTheme);
$('theme').onclick=()=>{const next=document.documentElement.dataset.theme==='light'?'dark':'light';try{localStorage.setItem(themeKey,next);}catch(e){}applyTheme(next);};
const layoutNote=v=>v.layout==='f7005'?'（u-boot/others/parameter tags/kernel/ubi，ubi 233 MiB）':v.layout==='d840n-ubi'?'（boot/bootweb/kernel/dtb/ubi，ubi 236 MiB；rootfs.ubi 写入为整机重置语义）':v.layout==='sg350h'?'（boot/ubiconcat0/kernel1/others/parameter tags/ubiconcat1/GN25L95_datas；ubi0 为两段 concat 共 211 MiB，本版仅识别与校验）':v.layout==='sg350h-stock'?'（原厂 14 分区：boot/kernel0/kernel1/others/parameter tags/usercfg/middleware/wlan/phoneapp0/osgi0/plugin_data/osgi1/phoneapp1/GN25L95_datas，本版仅识别与校验）':'';
const mb=n=>Math.round(n/1048576);
const isSG=()=>state&&(state.layout==='sg350h'||state.layout==='sg350h-stock');
const states={idle:'等待上传',receiving:'接收中',validating:'校验中',ready:'校验通过，等待明确确认',queued:'已确认，等待执行',writing:'正在擦写及读回校验',success:'写入及读回完成；尚待重启验证',failed:'任务失败，未报告成功',cancelled:'任务已取消'};
function log(s){$('logs').textContent+=(new Date().toLocaleTimeString()+' '+s+'\n');$('logs').scrollTop=$('logs').scrollHeight;}
/* A compacted restore stops at the partition end when new bad blocks leave no
 * slot for the tail. Say so once, with the size and whether it was padding. */
function warnTruncated(name,r){if(!r||!r.truncated)return;
log('注意：'+name+' 分区出现新坏块，尾部 '+(r.truncated/1024).toFixed(0)+' KiB 未写入（写到分区末尾即停，未越过边界）'+
(r.truncated_ff?'，尾部为 0xFF 填充，通常无影响':'，其中含非 0xFF 数据，该分区不完整'));}
async function post(path,body=''){const r=await fetch(path,{method:'POST',headers:{'X-Bootweb-Token':token,'Content-Type':'application/octet-stream'},body});const v=await r.json();if(!r.ok)throw Error(v.error||('HTTP '+r.status));return v;}
function buttons(){const ready=state&&state.state==='ready';const canUpg=state&&state.can_upgrade&&isSG();
const rSel=state&&state.partitions&&state.partitions.length>0&&$('part').value;const rIdle=state&&['idle','success','failed'].includes(state.state);
$('rupload').disabled=sending||!rIdle||!rSel||!$('rfile').files[0];
$('wrun').disabled=sending||!rIdle||!$('rfile').files[0]||!wrows.some(r=>r.cb.checked&&!r.cb.disabled);
$('upload').disabled=sending||!state||state.state!=='idle';$('cancel').disabled=sending||!state||!['ready','failed','receiving'].includes(state.state);$('confirmation').classList.toggle('hidden',!ready);$('confirm').disabled=!ready||!state.can_confirm||$('board').value.trim().toLowerCase()!==model().trim().toLowerCase()||!$('agree').checked;$('reboot').disabled=sending||!state||!state.can_reboot;$('boot').disabled=sending||!state||['receiving','queued','writing'].includes(state.state);$('upgrade').disabled=sending||!canUpg||!$('upgfile').files[0];$('upgSel').classList.toggle('hidden',!isSG());$('restoreSel').classList.toggle('hidden',!isSG());}
const hex=n=>'0x'+n.toString(16);
/* The pure arithmetic lives in core.js so tests/page_slice.js can require it;
 * these wrappers only bind the current /api/state to it. */
const geom=()=>BWCore.geom(state);
const partByName=n=>(state&&state.partitions||[]).find(p=>p.name===n);
const wholeKind=size=>BWCore.wholeKind(size,geom());
const writableRuns=p=>BWCore.writableRuns(p,geom());
const buildPlan=(parts,kind,whole,fileBytes)=>BWCore.plan(parts,kind,whole,geom(),
  Math.min((state&&state.upload_capacity)||16*1024*1024,16*1024*1024),fileBytes);
let whole=null,wrows=[];
function fillParts(){const sel=$('part');const cur=sel.value;while(sel.firstChild)sel.removeChild(sel.firstChild);for(const p of(state&&state.partitions)||[]){const o=document.createElement('option');o.value=p.name;o.textContent=p.name+' · '+(p.size/1048576)+' MiB'+(p.raw?' · 固定偏移':'');sel.appendChild(o);}if(cur)sel.value=cur;}
function buildWhole(){const box=$('wlist');while(box.firstChild)box.removeChild(box.firstChild);
wrows=[];const parts=(state&&state.partitions)||[],g=geom();
for(const p of parts){const runs=writableRuns(p),bytes=runs.reduce((a,r)=>a+r.size,0);
const row=document.createElement('label'),cb=document.createElement('input'),text=document.createElement('span');
cb.type='checkbox';cb.disabled=!bytes;cb.checked=!!bytes;cb.onchange=buttons;
text.textContent=p.name+' · '+hex(p.offset)+' · '+(p.size/1048576)+' MiB · '+(whole.oob?'oob 每页 '+g.page+'+'+whole.oob:'padbad')+(bytes<p.size?' · 受保护跳过 '+((p.size-bytes)/1048576)+' MiB':'')+(p.raw?' · 固定偏移读':'');
row.appendChild(cb);row.appendChild(text);box.appendChild(row);wrows.push({part:p,cb});}
$('wsum').textContent='识别为整片备份（'+(whole.oob?'带 OOB，每页 '+whole.stride+' 字节':'不带 OOB')+'）：'+parts.length+' 个分区，按偏移从小到大依次恢复；单包上限 '+Math.round(((state&&state.upload_capacity)||0)/1048576)+' MiB，超出自动切片。';}
function detectRestore(){const f=$('rfile').files[0];const p=partByName($('part').value);const el=$('rdetect');
whole=f?wholeKind(f.size):null;
$('whole').classList.toggle('hidden',!whole);$('single').classList.toggle('hidden',!!whole);
if(whole){el.textContent='';buildWhole();buttons();return;}
if(!f||!p){el.textContent='';buttons();return;}
const k=BWCore.fileKind(f.size,p,geom(),Math.min((state&&state.upload_capacity)||16*1024*1024,maxUpload));
el.textContent=k.note+(k.ok&&f.size>maxUpload?'；超过单包上限，将按 16 MiB 切片':'');buttons();}
function render(v){const changed=!state||state.state!==v.state;state=v;token=v.token;if(v.upload_capacity)maxUpload=v.upload_capacity;document.title=model()+' 恢复';$('title').textContent=model()+' 轻量恢复';$('boardName').textContent=model();$('notice').textContent=v.notice;$('notice').hidden=!v.notice;fillParts();
/* Partition list arrived after the file was picked: build the whole-dump rows,
 * but never rebuild them on a plain poll (that would drop the user's ticks). */
if(whole&&$('rfile').files[0]&&wrows.length!==((v.partitions||[]).length))buildWhole();$('limit').textContent=(v.max_squashfs_package?mb(v.max_squashfs_package)+' MiB（squashfs / 预构建 UBI）':'120 MiB');$('targetSel').classList.toggle('hidden',!isSG());$('device').textContent='型号：'+model()+'\n版本：'+(v.version||'未知')+'\n板型标识：'+v.board+'\n基底：'+v.base+'\n分区布局：'+v.layout+layoutNote(v)+'\n运行方式：'+v.mode+'\n环境变量：'+(!v.env||!v.env.known?'不可用':(v.env.needs_repair?'CRC 异常（不会自动修复）':'CRC 正常')+(v.env.ethaddr?' · MAC '+v.env.ethaddr:''));$('status').textContent=(states[v.state]||v.state)+(v.error?'：'+v.error:'');$('status').className=v.state==='failed'?'bad':v.state==='success'?'good':'';$('progress').value=v.total?Math.round(100*v.done/v.total):0;
if(v.result){$('summary').textContent='类型：'+v.result.kind+'\n包 SHA256：'+v.result.sha256+'\n'+v.result.writes.map(s=>s.name+'：'+s.length+' 字节 / 容量 '+s.capacity+' 字节\nSHA256 '+s.sha256).join('\n');}else $('summary').textContent='尚未取得通过校验的包';
if(v.phase)$('status').textContent+=' · '+v.phase;if(changed)log($('status').textContent);if(changed&&v.restore){
 const r=v.restore;
 if(r.skipped)log('本分区有 '+r.skipped+' 个坏块：不擦不写，'+(r.mode==='skipbad'?'紧凑写自动跳过，数据顺延到后面的好块':'镜像在该处为 0xFF，原位跳过、其余块按原偏移写入'));
 warnTruncated(r.partition,r);}
buttons();}
async function refresh(){if(polling)return;polling=true;try{const r=await fetch('/api/state',{cache:'no-store'});if(!r.ok)throw Error('HTTP '+r.status);render(await r.json());}catch(e){const writing=state&&state.state==='writing';$('status').textContent=writing?'擦写进行中，连接暂时不可用（请勿断电，页面会自动重连）':'连接中断：'+e.message+'。不会自动重试写入。';$('status').className=writing?'':'bad';$('upload').disabled=$('confirm').disabled=$('reboot').disabled=true;}finally{polling=false;}}
$('board').oninput=buttons;$('agree').onchange=buttons;$('upgfile').onchange=buttons;
$('rfile').onchange=detectRestore;$('part').onchange=detectRestore;$('rmode').onchange=detectRestore;
function showFile(){const f=$('file').files[0];if(!f){$('uploadText').textContent='';$('uploadText').className='';return;}const bad=f.size<1536||f.size>maxUpload;$('uploadText').textContent=f.name+' · '+(f.size/1048576).toFixed(1)+' MiB'+(bad?'（超出上限 '+mb(maxUpload)+' MiB）':'');$('uploadText').className=bad?'bad':'good';buttons();}
$('file').onchange=showFile;
$('upload').onclick=()=>{const file=$('file').files[0];if(!file)return log('请先选择更新包');if(file.size<1536||file.size>maxUpload)return log('文件长度超出上限 '+mb(maxUpload)+' MiB');sending=true;buttons();const tgt=isSG()?$('target').value:'';const upPath=tgt==='stock'?'/api/upload/stock':tgt==='zwrt'?'/api/upload/zwrt':'/api/upload';const x=new XMLHttpRequest();x.open('POST',upPath);x.setRequestHeader('X-Bootweb-Token',token);x.setRequestHeader('Content-Type','application/octet-stream');x.upload.onprogress=e=>{if(e.lengthComputable){$('up').value=100*e.loaded/e.total;$('uploadText').textContent=e.loaded+' / '+e.total+' 字节';}};x.onload=()=>{sending=false;try{const v=JSON.parse(x.responseText);if(x.status>=400)throw Error(v.error||'校验失败');render(v);log('完整上传与校验结束');}catch(e){log(e.message);refresh();}buttons();};x.onerror=()=>{sending=false;log('上传连接中断，不会执行或重试写入');refresh();};x.send(file);};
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
async function runPlan(plan,file){const total=plan.reduce((a,q)=>a+q.imgLen,0);let sent=0;
for(let i=0;i<plan.length;i++){const q=plan[i];
$('status').textContent='恢复 '+(i+1)+'/'+plan.length+'：'+q.name+' @'+hex(q.offset)+' · '+(q.len/1048576).toFixed(1)+' MiB';
const v=await uploadSlice('/api/upload/restore/'+q.name+'/'+q.mode+'/'+q.offset,file.slice(q.imgStart,q.imgStart+q.imgLen),loaded=>{
$('up').value=100*(sent+loaded)/total;$('uploadText').textContent=((sent+loaded)/1048576).toFixed(1)+' / '+(total/1048576).toFixed(1)+' MiB';});
sent+=q.imgLen;
const doneState=await confirmSlice(v);
log('已写 '+q.name+' '+hex(q.offset)+' + '+(q.len/1048576).toFixed(1)+' MiB（'+q.mode+'）'+(q.pad?'，末尾补 '+q.pad+' 字节 0xFF':'')+(doneState&&doneState.restore&&doneState.restore.skipped?'，跳过 '+doneState.restore.skipped+' 个坏块':''));
if(doneState&&doneState.state!=='success')throw Error(q.name+'：'+(doneState.error||('状态 '+doneState.state)));}
$('uploadText').textContent=(sent/1048576).toFixed(1)+' / '+(total/1048576).toFixed(1)+' MiB · 完成';
log('恢复结束：共写入 '+(sent/1048576).toFixed(1)+' MiB');}
$('rupload').onclick=async()=>{const file=$('rfile').files[0],p=partByName($('part').value);
if(!file)return log('请先选择分区备份镜像');if(!p)return log('请先选择分区');
if(whole)return log('这是整片备份：请勾选分区后用「按分区依次恢复」');
const g=geom(),cap=Math.min((state&&state.upload_capacity)||16*1024*1024,maxUpload);
const k=BWCore.fileKind(file.size,p,g,cap),pick=$('rmode').value,mode=pick||k.mode;
/* A file that ends part-way into an erase block is normal for a custom
 * firmware; the tail block is erased and only the file bytes are programmed,
 * so the rest reads back 0xFF. Ask once, then mark the request(s) "_pad" --
 * the device refuses such a size without that explicit consent. */
const pad=(g.erase-file.size%g.erase)%g.erase;
function confirmPad(){if(!pad)return true;
return confirm('检查：'+p.name+' 文件 '+file.size+' 字节，末尾差 '+pad+' 字节到 '+(g.erase/1024)+' KiB 整块边界。\n写入会擦除最后一块，只写文件内容，剩余 '+pad+' 字节保持 0xFF（等于补 0xFF）。\n确认继续？');}
/* The mode may be forced, but only into a shape its own size rule accepts;
 * the device repeats every check. */
if(!mode)return log(k.note);
if(mode==='padbad'&&file.size!==p.size&&file.size+pad!==p.size)return log('padbad 备份必须与分区等大（'+p.size+' 字节），当前 '+file.size+' 字节'+(pad?'（补 '+pad+' 字节 0xFF 后仍差 '+(p.size-file.size-pad)+' 字节）':''));
if(mode==='oob'&&k.mode!=='oob')return log('该文件不是本芯片的整片 OOB（页数×('+g.page+'+'+BWCore.spares(g).join('/')+')）：'+k.note);
if(mode==='skipbad'){
 if(file.size>maxUpload)return log('紧凑（skipbad）备份 '+mb(file.size)+' MiB 超过单包上限，且紧凑写不能切片：请改用 padbad 或整片备份');
 if(file.size>p.size)return log('skipbad 备份不能大于分区');
 if(p.raw)return log(p.name+' 按固定偏移读，紧凑写会移动内容：请用 padbad');
 if(!confirmPad())return log('已取消：未写入任何块');
 sending=true;buttons();try{$('uploadText').textContent='0 / '+file.size+' 字节';
  const v=await uploadSlice('/api/upload/restore/'+p.name+'/skipbad'+(pad?'_pad':''),file,loaded=>{$('up').value=100*loaded/file.size;$('uploadText').textContent=loaded+' / '+file.size+' 字节';});
  /* The device counted the partition's CURRENT bad blocks. When image + holes
   * no longer fit, the write stops at the partition end; say exactly how much
   * will be missing and let the user force it (the tail is often 0xFF). */
  const bad=(v.restore&&v.restore.bad)||0;
  if(bad*g.erase+file.size+pad>p.size){
   const over=(bad*g.erase+file.size+pad-p.size)/1024;
   if(!confirm('检查：'+p.name+' 现有 '+bad+' 个坏块（'+(bad*g.erase/1048576).toFixed(2)+' MiB），加紧凑镜像 '+(file.size/1048576).toFixed(2)+' MiB，超过分区 '+(p.size/1048576).toFixed(2)+' MiB 约 '+over.toFixed(0)+' KiB。\n继续写入会填到分区末尾即停，超出的尾部不会写入。\n仍要强行写入？')){
    await post('/api/cancel');log('已取消：未写入任何块');sending=false;buttons();refresh();return;}
   log('已确认强行写入：坏块 '+bad+' 个，预计尾部 '+((bad*g.erase+file.size+pad-p.size)/1024).toFixed(0)+' KiB 不写入');}
  const doneState=await confirmSlice(v);
  if(doneState&&doneState.state!=='success')throw Error(doneState.error||('状态 '+doneState.state));
  log('恢复完成：'+p.name+'（skipbad）');}catch(e){log('恢复未执行：'+e.message);refresh();}sending=false;buttons();return;}
const kind=mode==='oob'?{oob:k.oob,stride:k.stride}:{oob:0,stride:g.page};
if(mode!=='oob'&&!confirmPad())return log('已取消：未写入任何块');
const plan=buildPlan([p],kind,false,file.size);
if(!plan.length)return log('该分区全部落在受保护区间，未写入');
sending=true;buttons();
try{await runPlan(plan,file);}catch(e){log('恢复停止：'+e.message);refresh();}
sending=false;buttons();refresh();};
$('wrun').onclick=async()=>{const file=$('rfile').files[0];if(!file||!whole)return;
const parts=wrows.filter(r=>r.cb.checked&&!r.cb.disabled).map(r=>r.part);
if(!parts.length)return log('没有勾选任何可写分区');
const plan=buildPlan(parts,whole,true,file.size);
if(!plan.length)return log('计划为空：所选分区都落在受保护区间');
sending=true;buttons();
log('整片恢复：'+plan.length+' 片，共 '+(plan.reduce((a,q)=>a+q.imgLen,0)/1048576).toFixed(1)+' MiB，按分区依次写入');
try{await runPlan(plan,file);}catch(e){log('整片恢复停止：'+e.message+'（已完成的分区保持，未写入的分区未动）');refresh();}
sending=false;buttons();refresh();};
$('confirm').onclick=async()=>{if(!state||state.state!=='ready')return;const id=state.id,digest=state.result.sha256;const ok=confirm('确认写入 '+state.result.kind+'？\nSHA256 '+digest+'\n请勿断电。');if(!ok)return;$('confirm').disabled=true;try{render(await post('/api/confirm',id+'\n'+digest+'\n'));}catch(e){log(e.message);refresh();}};
$('upgrade').onclick=async()=>{const f=$('upgfile').files[0];if(!f)return log('请先选择 bootweb 镜像（.img）');if(f.size>1024*1024+64)return log('镜像超过 1 MiB 上限');sending=true;buttons();try{const v=await post('/api/upgrade',await f.arrayBuffer());log('镜像校验通过（sha256='+v.sha256+'），正在写入：先 0x4500000 暂存校验，后 0x4300000 运行槽；请留意下方 phase 进度');}catch(e){log('升级失败：'+e.message);}sending=false;buttons();refresh();};
$('cancel').onclick=async()=>{try{$('board').value='';$('agree').checked=false;render(await post('/api/cancel'));}catch(e){log(e.message);}};
$('boot').onclick=async()=>{if(!confirm('确认退出恢复模式，继续启动设备上已安装的系统？'))return;try{await post('/api/boot');log('已请求启动系统：本页将失去连接');}catch(e){log(e.message);}};
$('reboot').onclick=async()=>{if(!confirm('确认重启？重启后须检查系统与 U-Boot，才算完成升级验证。'))return;try{await post('/api/reboot');log('已请求重启');}catch(e){log(e.message);}};
let timer=null;function schedule(){clearTimeout(timer);const busy=sending||(state&&state.state==='writing');timer=setTimeout(()=>{if(!document.hidden)refresh();schedule();},busy?4000:1500);}
refresh();schedule();document.addEventListener('visibilitychange',()=>{if(!document.hidden)refresh();});
