// Integration checks against an isolated HTTP server and temporary state folder.
const assert=require('node:assert/strict');
const fs=require('node:fs');
const os=require('node:os');
const path=require('node:path');
const crypto=require('node:crypto');
process.env.SMARTCART_DATA_DIR=fs.mkdtempSync(path.join(os.tmpdir(),'smartcart-check-'));
process.env.SMARTCART_CSV_DIR=process.env.SMARTCART_DATA_DIR;
process.env.CART_API_KEY='test-cart';process.env.STATION_API_KEY='test-station';process.env.SEPAY_SECRET='test-secret';
const {app,state,limits,evaluate,bleStatus}=require('./server');
async function main(){
 const server=app.listen(0,'127.0.0.1');await new Promise(r=>server.once('listening',r));
 const base='http://127.0.0.1:'+server.address().port;
 const call=async(url,body,key='test-cart',header='X-Cart-Key')=>{
   const r=await fetch(base+url,{method:body?'POST':'GET',headers:{'Content-Type':'application/json',[header]:key},body:body?JSON.stringify(body):undefined});
   return {status:r.status,body:await r.json()};
 };
 try {
 const order=n=>({cart_id:'CART01',ma_don_hang:n,tong_tien:10000,danh_sach_mon:'Coca Cola'});
 assert.equal((await call('/api/order',order('DON1'),'wrong')).status,401);
 assert.equal((await call('/api/order',{...order('DON1'),tong_tien:-1})).status,400);
 for(const id of ['DON1','DON10']) assert.equal((await call('/api/order',order(id))).status,201);
 const bank={id:123,transferAmount:10000,content:'ThanhToanGioHang DON10',transferType:'in'};
 const signature='sha256='+crypto.createHmac('sha256','test-secret').update('123.'+JSON.stringify(bank)).digest('hex');
 const pay=async()=>fetch(base+'/api/webhook/bank',{method:'POST',headers:{'Content-Type':'application/json','x-sepay-timestamp':'123','x-sepay-signature':signature},body:JSON.stringify(bank)});
 assert.equal((await pay()).status,200);assert.equal(state.orders.DON10.paid,true);assert.equal(state.orders.DON1.paid,false);
 assert.equal((await call('/api/order',order('DON10'))).body.paid,true);
 assert.equal((await call('/api/order',{...order('DON10'),tong_tien:20000})).status,409);
 assert.equal((await (await pay()).json()).duplicate,true);
 assert.equal(Object.keys(state.transactions).length,1);
 const joinedCode='DONCART010000000001';
 await call('/api/order',order(joinedCode));
 const joined={id:124,transferAmount:10000,content:'ThanhToanGioHang'+joinedCode,transferType:'in'};
 const joinedSig='sha256='+crypto.createHmac('sha256','test-secret').update('124.'+JSON.stringify(joined)).digest('hex');
 const joinedResponse=await fetch(base+'/api/webhook/bank',{method:'POST',headers:{'Content-Type':'application/json','x-sepay-timestamp':'124','x-sepay-signature':joinedSig},body:JSON.stringify(joined)});
 assert.equal(joinedResponse.status,200);assert.equal(state.orders[joinedCode].paid,true);
 // Regression: real webhooks may contain whitespace and escaped Unicode.
 // The parsed/serialized JSON differs, but the signature over original bytes is valid.
 await call('/api/order',order('DONRAW42'));
 const raw=' { "id": 125, "transferAmount": 10000, "content": "ThanhToanGioHang DONRAW42", "transferType": "in", "note": "\\u0111\\u00e3 nhan" }\n';
 assert.notEqual(raw,JSON.stringify(JSON.parse(raw)));
 const rawSig='sha256='+crypto.createHmac('sha256','test-secret').update('125.').update(raw).digest('hex');
 const rawReply=await fetch(base+'/api/webhook/bank',{method:'POST',headers:{'Content-Type':'application/json','x-sepay-timestamp':'125','x-sepay-signature':rawSig},body:raw});
 assert.equal(rawReply.status,200);assert.equal(state.orders.DONRAW42.paid,true);
 await call('/api/order',order('DONRAW43'));
 const tampered=await fetch(base+'/api/webhook/bank',{method:'POST',headers:{'Content-Type':'application/json','x-sepay-timestamp':'125','x-sepay-signature':rawSig},body:raw.replace('DONRAW42','DONRAW43')});
 assert.equal(tampered.status,403);assert.equal(state.orders.DONRAW43.paid,false);
 const cart={cart_id:'CART01',item_count:1,weight_alarm:false,weight_ready:true,checkout:false,weight_g:300};
 assert.equal((await call('/api/cart/state',cart)).status,200);
 const demo={...cart,weight_check_enabled:false,weight_alarm:true,weight_ready:false,weight_g:null};
 assert.equal((await call('/api/cart/state',demo)).status,200);
 assert.equal(state.carts.CART01.weightCheckEnabled,false);
 assert.equal(state.carts.CART01.weightAlarm,false);
 assert.equal(state.carts.CART01.weightG,null);
 assert(!state.alerts.some(a=>a.kind==='WEIGHT_ALARM'&&!a.resolved));
 assert.equal((await call('/api/cart/state',{...demo,weight_check_enabled:'false'})).status,400);
 assert.equal((await call('/api/cart/state',cart)).status,200);
 assert.equal(state.carts.CART01.weightCheckEnabled,true);
 const seen=rssi=>call('/api/ble/seen',{station_id:'STATION01',cart_id:'CART01',rssi},'test-station','X-API-Key');
 assert.equal((await seen(-90)).status,200);
 let now=Date.now();state.carts.CART01.weakSince=now-limits.weakHold-1;evaluate(now);
 assert(state.alerts.some(a=>a.kind==='BLE_WEAK'&&!a.resolved));
 assert.equal(bleStatus().carts.CART01.distanceEstimateM,null);
 for(let i=0;i<8;i++) await seen(-50);
 assert(!state.alerts.some(a=>a.kind==='BLE_WEAK'&&!a.resolved));
 now=Date.now();state.carts.CART01.lastBleAt=now-limits.bleTimeout-1;evaluate(now);
 assert(state.alerts.some(a=>a.kind==='BLE_LOST'&&!a.resolved));
 state.stations.STATION01.lastSeen=now-limits.stationTimeout-1;evaluate(now);
 assert(state.alerts.some(a=>a.kind==='STATION_OFFLINE'&&!a.resolved));
 assert(!state.alerts.some(a=>a.kind==='BLE_LOST'&&!a.resolved));
 // Never-seen cart with a live station still raises an unknown/lost BLE incident.
 state.stations.STATION01.lastSeen=now;state.carts.CART01.lastBleAt=0;evaluate(now);
 assert(state.alerts.some(a=>a.kind==='BLE_LOST'&&!a.resolved));
 delete require.cache[require.resolve('./server')];const recovered=require('./server');
 assert.equal(recovered.state.orders.DON10.paid,true);
 console.log('PASS: auth, validation, exact payment ID, retries, replay deduplication, persistence, weak/lost/recovered BLE, station offline');
 } finally { await new Promise(r=>server.close(r)); fs.rmSync(process.env.SMARTCART_DATA_DIR,{recursive:true,force:true}); }
}
main().catch(e=>{console.error(e);process.exitCode=1});
