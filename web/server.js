const express = require('express');
const fs = require('fs');
const path = require('path');
const crypto = require('crypto');
const app = express();
// Keep the working webhook signing scheme. Load its existing secret locally.
let local = {};
const dataDir = process.env.SMARTCART_DATA_DIR || path.join(__dirname, 'data');
const csvDir = process.env.SMARTCART_CSV_DIR || __dirname;
try { local = JSON.parse(fs.readFileSync(path.join(__dirname, 'config.local.json'), 'utf8').replace(/^\uFEFF/,'')); }
catch(e) { if(e.code !== 'ENOENT') throw e; }
const setting = (k, fallback) => process.env[k] ?? local[k] ?? fallback;
const secret = setting('SEPAY_SECRET', '');
const cartKey = setting('CART_API_KEY', '');
const stationKey = setting('STATION_API_KEY', '');
const limits = {
 targetRangeM: Number(setting('BLE_TARGET_RANGE_M', 7)),
 bleTimeout: Number(setting('BLE_TIMEOUT_MS', 12000)),
 stationTimeout: Number(setting('STATION_TIMEOUT_MS', 15000)),
 cartTimeout: Number(setting('CART_TIMEOUT_MS', 15000)),
 weakRssi: Number(setting('BLE_WEAK_RSSI', -80)),
 recoverRssi: Number(setting('BLE_RECOVER_RSSI', -74)),
 weakHold: Number(setting('BLE_WEAK_HOLD_MS', 6000)),
 rssiAt1m: Number(setting('BLE_RSSI_AT_1M', -59)),
 pathLoss: Number(setting('BLE_PATH_LOSS_N', 2.5)),
 distanceCalibrated: setting('BLE_DISTANCE_CALIBRATED', false) === true || setting('BLE_DISTANCE_CALIBRATED', false) === 'true'
};
if(Object.entries(limits).some(([k,v]) => k!=='distanceCalibrated' && !Number.isFinite(v)) || limits.bleTimeout<=0 || limits.stationTimeout<=0 || limits.cartTimeout<=0 || limits.weakHold<=0 || limits.pathLoss<=0 || limits.recoverRssi<=limits.weakRssi) throw Error('Invalid BLE configuration');
fs.mkdirSync(dataDir, { recursive:true });
const stateFile = path.join(dataDir, 'state.json');
let state = { orders:{}, carts:{}, stations:{}, alerts:[], transactions:{} };
try { state = {...state, ...JSON.parse(fs.readFileSync(stateFile, 'utf8'))}; }
catch(e) { if(e.code!=='ENOENT') throw e; } // Never silently discard damaged payment data.
function persist() {
 const tmp=stateFile+'.tmp'; fs.writeFileSync(tmp,JSON.stringify(state,null,2)); fs.renameSync(tmp,stateFile);
}
const validId = s => typeof s==='string' && /^[A-Za-z0-9_-]{1,32}$/.test(s);
const knownCart = id => id===setting('CART_ID','CART01');
const knownStation = id => id===setting('STATION_ID','STATION01');
function auth(expected,header) { return (req,res,next)=> {
 if(!expected) return res.status(503).json({error:'Device key not configured'});
 const a=Buffer.from(req.get(header)||''),b=Buffer.from(expected);
 if(a.length!==b.length || !crypto.timingSafeEqual(a,b)) return res.status(401).json({error:'Unauthorized'});
 next();
}; }
const cartAuth=auth(cartKey,'X-Cart-Key'), stationAuth=auth(stationKey,'X-API-Key');
app.use('/api/webhook/bank',(req,res,next)=>{
 res.on('finish',()=>console.info('[BANK WEBHOOK]',JSON.stringify({at:new Date().toISOString(),status:res.statusCode,result:res.locals.bankResult||'parse_or_route_error'})));
 next();
});
app.use(express.json({limit:'32kb',verify:(req,res,buffer)=>{
 if(req.path==='/api/webhook/bank') req.rawBody=Buffer.from(buffer);
}}));
function alert(id,kind,active,message,now) {
 const existing=state.alerts.find(a=>a.cartId===id && a.kind===kind && !a.resolved);
 if(active && !existing) {
   state.alerts.unshift({id:crypto.randomUUID(),cartId:id,kind,message,createdAt:now,resolved:false});
   // Retain every active incident; cap resolved history only.
   let resolved=0; state.alerts=state.alerts.filter(a=>!a.resolved || ++resolved<=200);
   console.warn(`[ALERT] ${id} ${kind}: ${message}`);
 } else if(!active && existing) { existing.resolved=true; existing.resolvedAt=now; }
}
function pending(id,c) {
 return c.itemCount>0 || Object.values(state.orders).some(o=>o.cart_id===id && !o.paid);
}
function evaluate(now=Date.now()) {
 const station=state.stations[setting('STATION_ID','STATION01')];
 const stationOnline=!!station && now-station.lastSeen<limits.stationTimeout;
 alert('SYSTEM','STATION_OFFLINE',!stationOnline,'Trạm BLE chưa kết nối hoặc mất liên lạc; chưa xác định được phạm vi giỏ',now);
 for(const [id,c] of Object.entries(state.carts)) {
   const active=pending(id,c), seen=!!c.lastBleAt && now-c.lastBleAt<=limits.bleTimeout;
   alert(id,'CART_OFFLINE',now-c.lastCartAt>limits.cartTimeout,'Giỏ mất liên lạc Wi-Fi; trạng thái cân có thể đã cũ',now);
   alert(id,'BLE_LOST',active && stationOnline && !seen,'Giỏ còn hàng/đơn chưa trả tiền: mất BLE hoặc chưa được trạm nhận diện',now);
   alert(id,'BLE_WEAK',active && stationOnline && seen && !!c.weakSince && now-c.weakSince>=limits.weakHold,'Sóng BLE yếu kéo dài: giỏ có thể vượt vùng giám sát',now);
   alert(id,'WEIGHT_ALARM',!!c.weightAlarm,'Khối lượng giỏ không khớp hoặc cân chưa sẵn sàng',now);
 }
 return stationOnline;
}
function bleStatus() {
 const now=Date.now(),stationOnline=evaluate(now);
 const carts=Object.fromEntries(Object.entries(state.carts).map(([id,c])=> {
   const bleOnline=stationOnline && !!c.lastBleAt && now-c.lastBleAt<=limits.bleTimeout;
   return [id,{...c,bleOnline,cartOnline:now-c.lastCartAt<=limits.cartTimeout,
     distanceEstimateM:bleOnline && limits.distanceCalibrated && Number.isFinite(c.rssi)?Number(Math.pow(10,(limits.rssiAt1m-c.rssi)/(10*limits.pathLoss)).toFixed(1)):null,
     rangeStatus:!stationOnline?'UNKNOWN':!bleOnline?'LOST':c.weakSince && now-c.weakSince>=limits.weakHold?'WEAK':'IN_RANGE'}];
 }));
 return {stationOnline,carts,alerts:state.alerts,limits};
}
app.get('/',(req,res)=>res.sendFile(path.join(__dirname,'index.html')));
app.get('/api/ble/status',(req,res)=>res.json(bleStatus()));
function day(t) { return new Date(t).toLocaleDateString('en-CA',{timeZone:'Asia/Ho_Chi_Minh'}); }
app.get('/api/dashboard',(req,res)=> {
 const orders=Object.entries(state.orders).filter(([,o])=>o.paid && day(o.paidAt)===day(Date.now())).map(([maDon,o])=>({maDon,...o}));
 res.json({dailyTotal:orders.reduce((s,o)=>s+o.tong_tien,0),orders,ble:bleStatus()});
});
app.post('/api/order',cartAuth,(req,res)=> {
 const {cart_id,ma_don_hang,tong_tien,danh_sach_mon}=req.body||{};
 if(!knownCart(cart_id) || !validId(ma_don_hang) || !/^DON[A-Z0-9]+$/.test(ma_don_hang) || !Number.isSafeInteger(tong_tien) || tong_tien<=0 || tong_tien>100000000 || typeof danh_sach_mon!=='string' || danh_sach_mon.length>2000) return res.status(400).json({error:'Invalid order'});
 const old=state.orders[ma_don_hang];
 if(old) {
   if(old.cart_id!==cart_id || old.tong_tien!==tong_tien || old.danh_sach_mon!==danh_sach_mon) return res.status(409).json({error:'Order ID reused with different contents'});
   return res.json({ok:true,paid:old.paid});
 }
 state.orders[ma_don_hang]={cart_id,tong_tien,danh_sach_mon,paid:false,timestamp:Date.now()};
 persist(); res.status(201).json({ok:true,paid:false});
});
app.get('/api/status',cartAuth,(req,res)=> {
 const o=state.orders[req.query.ma_don_hang];
 if(!o) return res.status(404).json({error:'Order not found'});
 res.json({paid:o.paid});
});
app.post('/api/cart/state',cartAuth,(req,res)=> {
 const b=req.body||{};
 if(!knownCart(b.cart_id) || !Number.isInteger(b.item_count) || b.item_count<0 || b.item_count>5 || ['weight_alarm','weight_ready','checkout'].some(k=>typeof b[k]!=='boolean') || (b.weight_g!==null && !Number.isFinite(b.weight_g))) return res.status(400).json({error:'Invalid state'});
 if(b.weight_check_enabled!==undefined && typeof b.weight_check_enabled!=='boolean') return res.status(400).json({error:'Invalid weight mode'});
 const weightCheckEnabled=b.weight_check_enabled!==false;
 state.carts[b.cart_id]={...state.carts[b.cart_id],itemCount:b.item_count,weightCheckEnabled,weightAlarm:weightCheckEnabled && b.weight_alarm,weightReady:weightCheckEnabled && b.weight_ready,checkout:b.checkout,phase:b.phase,weightG:weightCheckEnabled?b.weight_g:null,lastCartAt:Date.now()};
 evaluate(); persist(); res.json({ok:true});
});
app.post('/api/ble/station/heartbeat',stationAuth,(req,res)=> {
 if(!knownStation(req.body?.station_id)) return res.status(400).json({error:'Unknown station'});
 state.stations[req.body.station_id]={lastSeen:Date.now()}; evaluate(); persist(); res.json({ok:true});
});
app.post('/api/ble/seen',stationAuth,(req,res)=> {
 const {station_id,cart_id,rssi}=req.body||{},now=Date.now();
 if(!knownStation(station_id) || !knownCart(cart_id) || !Number.isInteger(rssi) || rssi<-127 || rssi>0) return res.status(400).json({error:'Invalid BLE observation'});
 state.stations[station_id]={lastSeen:now};
 const c=state.carts[cart_id]||{lastCartAt:0,itemCount:0};
 // Restart filter after a gap so a stale strong reading cannot mask a newly weak signal.
 c.rssi=!c.lastBleAt || now-c.lastBleAt>limits.bleTimeout?rssi:0.35*rssi+0.65*c.rssi;
 c.rawRssi=rssi; c.lastBleAt=now; c.lastStation=station_id;
 if(c.rssi<=limits.weakRssi) { if(!c.weakSince) c.weakSince=now; }
 else if(c.rssi>=limits.recoverRssi) c.weakSince=0;
 state.carts[cart_id]=c; evaluate(now); persist(); res.json({ok:true});
});
function exportCsv() {
 // Rebuild from durable paid orders: retry/restart cannot append duplicate revenue.
 const groups={};
 const cell=x=>'"'+String(x).replace(/"/g,'""').replace(/^[=+@-]/,"'$&")+'"';
 for(const [id,o] of Object.entries(state.orders)) if(o.paid) {
   const d=new Date(o.paidAt),parts=new Intl.DateTimeFormat('en-GB',{timeZone:'Asia/Ho_Chi_Minh',month:'2-digit',year:'numeric'}).formatToParts(d);
   const get=t=>parts.find(p=>p.type===t).value;
   const file=`doanh_thu_smartcart_${get('month')}_${get('year')}.csv`;
   (groups[file]??=[]).push([d.toLocaleString('vi-VN',{timeZone:'Asia/Ho_Chi_Minh'}),id,o.danh_sach_mon,o.tong_tien].map(cell).join(','));
 }
 for(const [file,rows] of Object.entries(groups)) {
   const target=path.join(csvDir,file),tmp=target+'.tmp';
   fs.writeFileSync(tmp,'\uFEFFThời Gian,Mã Đơn,Danh Sách Món,Tổng Tiền (VNĐ)\n'+rows.join('\n')+'\n'); fs.renameSync(tmp,target);
 }
}
app.post('/api/webhook/bank',(req,res)=> {
 const reply=(status,body,result)=>{res.locals.bankResult=result;return res.status(status).json(body)};
 if(!secret) return reply(503,{error:'SEPAY_SECRET missing'},'secret_missing');
 const timestamp=req.get('x-sepay-timestamp')||'',signature=req.get('x-sepay-signature')||'';
 if(!timestamp || !signature) return reply(403,{error:'HMAC headers missing'},'hmac_headers_missing_check_sepay_auth_method');
 // SePay signs original bytes, including whitespace and escaped Unicode.
 // Never recreate the signed payload using JSON.stringify(req.body).
 if(!Buffer.isBuffer(req.rawBody)) return reply(400,{error:'JSON body required'},'raw_json_body_missing');
 const expected='sha256='+crypto.createHmac('sha256',secret).update(timestamp+'.').update(req.rawBody).digest('hex');
 const a=Buffer.from(signature),b=Buffer.from(expected);
 if(a.length!==b.length || !crypto.timingSafeEqual(a,b)) return reply(403,{error:'Invalid signature'},'invalid_signature_check_secret');
 const {id,transferAmount,content,transferType}=req.body||{};
 if(typeof content!=='string' || !Number.isFinite(Number(transferAmount)) || Number(transferAmount)<=0) return reply(400,{error:'Invalid bank payload'},'invalid_payload');
 if(transferType && transferType!=='in') return reply(200,{success:true,ignored:true},'outgoing_transfer_ignored');
 // Use SePay transaction ID when available; canonical fallback deduplicates old payloads.
 const tx=id!==undefined?'id:'+String(id):'hash:'+crypto.createHash('sha256').update(JSON.stringify(req.body)).digest('hex');
 if(state.transactions[tx]) return reply(200,{success:true,duplicate:true},'duplicate_transaction');
 // Exact alphanumeric tokens; DON1 can never match DON10.
 const upper=content.toUpperCase();
 const tokens=upper.match(/[A-Z0-9]+/g)||[];
 // Banks may strip spaces from the QR memo. Extract the complete numeric suffix,
 // rather than substring matching DON1 inside DON10.
 tokens.push(...(upper.replace(/[^A-Z0-9]/g,'').match(/DON[A-Z]*[0-9]+/g)||[]));
 const matches=Object.entries(state.orders).filter(([code])=>tokens.includes(code));
 if(matches.length!==1) return reply(200,{success:true,unmatched:true},'order_code_not_found_or_ambiguous');
 const [code,o]=matches[0];
 if(!o.paid && Number(transferAmount)>=o.tong_tien) {
   o.paid=true; o.paidAt=Date.now(); o.transactionId=tx; state.transactions[tx]={order:code,at:o.paidAt};
   evaluate(); persist();
   console.info('[PAYMENT CONFIRMED]',code,'amount',o.tong_tien);
   try { exportCsv(); } catch(e) { console.error('CSV export failed; payment is saved:',e.message); }
   return reply(200,{success:true},'payment_confirmed');
 }
 return reply(200,{success:true},o.paid?'order_already_paid':'insufficient_amount');
});
app.use((err,req,res,next)=> { console.error(err.message); res.status(500).json({error:'Server error'}); });
if(require.main===module) {
 exportCsv();
 setInterval(()=>{try{evaluate();persist();}catch(e){console.error(e.message);}},1000);
 app.listen(Number(setting('PORT',3000)),()=>console.log('SmartCart server ready'));
}
module.exports={app,state,limits,evaluate,bleStatus,persist};
