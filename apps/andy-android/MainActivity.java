package vn.andy.smarthome;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.ActivityNotFoundException;
import android.net.nsd.NsdManager;
import android.net.nsd.NsdServiceInfo;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.security.keystore.KeyGenParameterSpec;
import android.security.keystore.KeyProperties;
import android.util.Base64;
import java.net.HttpURLConnection;
import java.net.URL;
import java.io.InputStream;
import java.io.ByteArrayOutputStream;
import java.security.KeyStore;
import javax.crypto.Cipher;
import javax.crypto.KeyGenerator;
import javax.crypto.SecretKey;
import javax.crypto.spec.GCMParameterSpec;
import android.speech.RecognizerIntent;
import java.util.ArrayList;
import org.json.JSONObject;
import android.os.Bundle;
import android.graphics.Color;
import android.net.Uri;
import android.view.View;
import android.view.WindowInsets;
import android.view.inputmethod.InputMethodManager;
import android.content.Context;
import android.content.res.ColorStateList;
import android.text.InputType;
import android.widget.*;
import android.webkit.*;
import java.io.ByteArrayInputStream;
import java.nio.charset.StandardCharsets;

public class MainActivity extends Activity {
    private final int BG=Color.rgb(9,19,31), SURFACE=Color.rgb(20,35,53),
        INK=Color.rgb(244,247,253), MUTED=Color.rgb(161,178,198), GREEN=Color.rgb(28,109,117);
    private WebView web;
    private EditText address;
    private TextView status;
    private volatile String host="";
    private static final int SPEECH_REQUEST=410;
    private String voiceHost="", voiceId="", voiceToken="";
    private LinearLayout networkPanel;
    private Button voiceButton;
    private final Handler handler=new Handler(Looper.getMainLooper());
    private NsdManager nsd;
    private NsdManager.DiscoveryListener discovery;
    private int sequence=0;
    private boolean resolving=false;
    private volatile String deviceId="", sessionToken="";
    private static final String SERVICE="_andyhome._tcp.";
    private static final String KEY_ALIAS="AndyPairV2";
    private volatile boolean destroyed=false;
    private int dp(int n){return (int)(n*getResources().getDisplayMetrics().density+0.5f);}
    private TextView text(String v,int size,int color){
        TextView t=new TextView(this);t.setText(v);t.setTextSize(size);t.setTextColor(color);return t;
    }
    private Button button(String label){
        Button b=new Button(this);b.setText(label);b.setAllCaps(false);b.setTextColor(INK);
        b.setBackgroundTintList(ColorStateList.valueOf(GREEN));return b;
    }
    private static boolean privateIp(String value) {
        if(!value.matches("[0-9]{1,3}(\\.[0-9]{1,3}){3}"))return false;
        String[] a=value.split("\\.");int[] v=new int[4];
        for(int i=0;i<4;i++){
            if(a[i].length()>1&&a[i].startsWith("0"))return false;
            v[i]=Integer.parseInt(a[i]);if(v[i]>255)return false;
        }
        return v[0]==10 || (v[0]==172&&v[1]>=16&&v[1]<=31) || (v[0]==192&&v[1]==168);
    }
    private boolean allowed(Uri u) {
        return u!=null&&!host.isEmpty()&&"http".equals(u.getScheme())&&host.equals(u.getHost())
            &&u.getPort()==8080&&u.getUserInfo()==null;
    }
    private String pairedId(){return getPreferences(MODE_PRIVATE).getString("device_id","");}
    private boolean validId(String id){return id!=null&&id.matches("andy-[0-9a-f]{6}");}
    private boolean validToken(String token){return token!=null&&token.matches("[0-9a-f]{32}");}
    private SecretKey keyStoreKey() throws Exception {
        KeyStore ks=KeyStore.getInstance("AndroidKeyStore");ks.load(null);
        if(ks.containsAlias(KEY_ALIAS))return (SecretKey)ks.getKey(KEY_ALIAS,null);
        KeyGenerator gen=KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES,"AndroidKeyStore");
        gen.init(new KeyGenParameterSpec.Builder(KEY_ALIAS,KeyProperties.PURPOSE_ENCRYPT|KeyProperties.PURPOSE_DECRYPT)
            .setBlockModes(KeyProperties.BLOCK_MODE_GCM).setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE).build());
        return gen.generateKey();
    }
    private void saveToken(String id,String token) throws Exception{
        Cipher c=Cipher.getInstance("AES/GCM/NoPadding");
        c.init(Cipher.ENCRYPT_MODE,keyStoreKey());
        c.updateAAD(id.getBytes(StandardCharsets.UTF_8));
        String enc=Base64.encodeToString(c.getIV(),Base64.NO_WRAP)+":"+Base64.encodeToString(c.doFinal(token.getBytes(StandardCharsets.UTF_8)),Base64.NO_WRAP);
        if(!getPreferences(MODE_PRIVATE).edit().putString("device_id",id).putString("pair_cipher",enc).commit())
            throw new java.io.IOException("Storage");
    }
    private String loadToken(String id){
        if(!id.equals(pairedId()))return "";
        try{
            String[] a=getPreferences(MODE_PRIVATE).getString("pair_cipher","").split(":");
            if(a.length!=2)return "";
            Cipher c=Cipher.getInstance("AES/GCM/NoPadding");
            c.init(Cipher.DECRYPT_MODE,keyStoreKey(),new GCMParameterSpec(128,Base64.decode(a[0],Base64.NO_WRAP)));
            c.updateAAD(id.getBytes(StandardCharsets.UTF_8));
            String token=new String(c.doFinal(Base64.decode(a[1],Base64.NO_WRAP)),StandardCharsets.UTF_8);
            return validToken(token)?token:"";
        }catch(Exception e){return "";}
    }
    private void forgetPair(){
        sessionToken="";
        getPreferences(MODE_PRIVATE).edit().remove("pair_cipher").remove("device_id").apply();
        if(web!=null&&allowed(Uri.parse(web.getUrl()==null?"":web.getUrl())))web.evaluateJavascript("if(typeof forget==='function')forget()",null);
        status.setText("Đã quên mã ghép nối trên app.");
    }
    private JSONObject probe(String ip,String path,String token) throws Exception{
        return requestJson(ip,path,token,false);
    }
    private static class HttpFailure extends java.io.IOException {
        final int code; HttpFailure(int code,String message){super(message);this.code=code;}
    }
    private JSONObject requestJson(String ip,String path,String token,boolean post) throws Exception{
        if(!privateIp(ip))throw new java.io.IOException("IP");
        HttpURLConnection c=(HttpURLConnection)new URL("http://"+ip+":8080"+path).openConnection();
        c.setConnectTimeout(2000);c.setReadTimeout(2500);c.setInstanceFollowRedirects(false);
        c.setRequestProperty("Cache-Control","no-store");
        if(!token.isEmpty())c.setRequestProperty("X-Andy-Key",token);
        try{
            if(post){c.setRequestProperty("X-Andy-Source","voice");c.setRequestMethod("POST");c.setDoOutput(true);c.setFixedLengthStreamingMode(0);c.getOutputStream().close();}
            int code=c.getResponseCode();
            if(code!=200){
                String message="HTTP "+code;
                if(post&&c.getErrorStream()!=null)try(InputStream in=c.getErrorStream()){
                    byte[] err=new byte[512];int n=in.read(err);
                    if(n>0)message=new String(err,0,n,StandardCharsets.UTF_8);
                }
                throw new HttpFailure(code,message);
            }
            ByteArrayOutputStream buf=new ByteArrayOutputStream();
            try(InputStream in=c.getInputStream()){
                byte[] block=new byte[256];int n;
                while((n=in.read(block))!=-1){if(buf.size()+n>8192)throw new java.io.IOException("Response");buf.write(block,0,n);}
            }
            return new JSONObject(new String(buf.toByteArray(),StandardCharsets.UTF_8));
        }finally{c.disconnect();}
    }
    private void stopDiscovery(){
        NsdManager.DiscoveryListener d=discovery;discovery=null;resolving=false;
        if(d!=null&&nsd!=null)try{nsd.stopServiceDiscovery(d);}catch(Exception ignored){}
    }
    private void startDiscovery(){
        stopDiscovery();final int seq=++sequence;
        status.setText("Đang tìm Andy trong Wi-Fi nội bộ…");
        nsd=(NsdManager)getSystemService(Context.NSD_SERVICE);
        if(nsd==null){status.setText("Không có NSD. Nhập IP thủ công.");return;}
        final NsdManager.DiscoveryListener listener=new NsdManager.DiscoveryListener(){
            public void onDiscoveryStarted(String type){}
            public void onDiscoveryStopped(String type){}
            public void onServiceLost(NsdServiceInfo service){}
            public void onStartDiscoveryFailed(String type,int error){runOnUiThread(new Runnable(){public void run(){if(seq==sequence){stopDiscovery();status.setText("Không tìm được tự động. Nhập IP hoặc thử lại.");}}});}
            public void onStopDiscoveryFailed(String type,int error){}
            public void onServiceFound(final NsdServiceInfo service){
                runOnUiThread(new Runnable(){public void run(){
                    String name=service.getServiceName();
                    if(destroyed||seq!=sequence||discovery==null||resolving||!validId(name))return;
                    if(!pairedId().isEmpty()&&!pairedId().equals(name))return;
                    resolving=true;
                    try{nsd.resolveService(service,new NsdManager.ResolveListener(){
                        public void onResolveFailed(NsdServiceInfo info,int error){runOnUiThread(new Runnable(){public void run(){if(seq==sequence)resolving=false;}});}
                        public void onServiceResolved(final NsdServiceInfo info){runOnUiThread(new Runnable(){public void run(){
                            if(destroyed||seq!=sequence||discovery==null)return;
                            resolving=false;
                            if(info.getHost()==null||info.getPort()!=8080)return;
                            String ip=info.getHost().getHostAddress();
                            if(!privateIp(ip))return;
                            stopDiscovery();probeCandidate(ip,info.getServiceName(),false,false);
                        }});}
                    });}catch(Exception ex){resolving=false;}
                }});
            }
        };
        discovery=listener;
        try{nsd.discoverServices(SERVICE,NsdManager.PROTOCOL_DNS_SD,listener);}
        catch(Exception e){stopDiscovery();status.setText("Không tìm được tự động. Nhập IP thủ công.");return;}
        handler.postDelayed(new Runnable(){public void run(){if(!destroyed&&seq==sequence&&discovery!=null){stopDiscovery();status.setText("Chưa tìm thấy Andy. Cùng Wi-Fi chưa? Có thể nhập IP thủ công.");}}},9000);
    }
    private void probeCandidate(final String ip,final String expected,final boolean manual,final boolean fallbackScan){
        if(!privateIp(ip)){status.setText("Nhập IPv4 nội bộ hợp lệ hoặc bấm Tìm Andy.");return;}
        stopDiscovery();final int seq=++sequence;
        status.setText("Đang kiểm tra Andy tại "+ip+"…");
        new Thread(new Runnable(){public void run(){
            try{
                JSONObject info=probe(ip,"/api/info","");
                final String id=info.optString("id");
                if(!"andy-home-v2".equals(info.optString("product"))||info.optInt("port")!=8080||!validId(id)||
                    (!expected.isEmpty()&&!expected.equals(id)))throw new java.io.IOException("Identity");
                runOnUiThread(new Runnable(){public void run(){
                    if(destroyed||seq!=sequence)return;
                    String old=pairedId();
                    if(!old.isEmpty()&&!old.equals(id)&&!manual){status.setText("Không khớp Andy đã ghép nối.");if(fallbackScan)startDiscovery();return;}
                    if(old.isEmpty()||!old.equals(id)){
                        new AlertDialog.Builder(MainActivity.this).setTitle("Kết nối "+id)
                            .setMessage("Địa chỉ "+ip+":8080. Xác nhận đây là ESP32 của m. Mã ghép nối cũ không dùng cho thiết bị khác.")
                            .setNegativeButton("Hủy",null).setPositiveButton("Kết nối",new android.content.DialogInterface.OnClickListener(){
                                public void onClick(android.content.DialogInterface d,int w){
                                    if(seq!=sequence)return;
                                    getPreferences(MODE_PRIVATE).edit().remove("pair_cipher").putString("device_id",id).apply();
                                    openDevice(ip,id);
                                }
                            }).show();
                    }else openDevice(ip,id);
                }});
            }catch(Exception e){runOnUiThread(new Runnable(){public void run(){
                if(destroyed||seq!=sequence)return;
                if(fallbackScan)startDiscovery();else status.setText("Không xác nhận được firmware Andy ở IP này. Kiểm tra mạng hoặc Tìm Andy.");
            }});}
        }}).start();
    }
    private void openDevice(String ip,String id){
        host=ip;deviceId=id;sessionToken=loadToken(id);address.setText(ip);
        getPreferences(MODE_PRIVATE).edit().putString("last_ip",ip).putString("device_id",id).apply();
        InputMethodManager keyboard=(InputMethodManager)getSystemService(Context.INPUT_METHOD_SERVICE);
        if(keyboard!=null)keyboard.hideSoftInputFromWindow(address.getWindowToken(),0);
        web.stopLoading();status.setText("Đang kết nối "+id+"…");
        web.clearHistory();web.loadUrl("http://"+host+":8080/");
    }
    private void loginWeb(){
        if(!validToken(sessionToken)||!allowed(Uri.parse(web.getUrl()==null?"":web.getUrl())))return;
        String js="(function(){if(typeof connected==='undefined')return;var k=document.getElementById('key');if(k){k.value="+
            JSONObject.quote(sessionToken)+";var r=document.getElementById('remember');if(r)r.checked=false;document.getElementById('connect').click();}})()";
        web.evaluateJavascript(js,null);
    }
    private void pairDialog(){
        if(host.isEmpty()||!validId(deviceId)){status.setText("Tìm Andy trước rồi ghép nối.");return;}
        final EditText field=new EditText(this);field.setSingleLine(true);field.setHint("Mã 32 ký tự từ Serial Monitor");
        field.setInputType(InputType.TYPE_CLASS_TEXT|InputType.TYPE_TEXT_VARIATION_PASSWORD);
        new AlertDialog.Builder(this).setTitle("Ghép nối "+deviceId).setView(field)
            .setMessage("Mã được giữ riêng trên app và ESP32. Chỉ ghép nối trên Wi-Fi tin cậy.")
            .setNegativeButton("Hủy",null).setPositiveButton("Lưu và kết nối",new android.content.DialogInterface.OnClickListener(){
                public void onClick(android.content.DialogInterface d,int w){
                    final String token=field.getText().toString().trim().toLowerCase(java.util.Locale.ROOT);
                    if(!validToken(token)){status.setText("Mã phải có đúng 32 ký tự HEX.");return;}
                    final String ip=host,id=deviceId;
                    status.setText("Đang xác thực mã…");
                    new Thread(new Runnable(){public void run(){
                        try{
                            JSONObject info=probe(ip,"/api/info","");
                            if(!id.equals(info.optString("id"))||!"andy-home-v2".equals(info.optString("product")))throw new java.io.IOException("Identity");
                            probe(ip,"/api/status",token);
                            runOnUiThread(new Runnable(){public void run(){
                                if(destroyed||!ip.equals(host)||!id.equals(deviceId))return;
                                sessionToken=token;
                                try{saveToken(id,token);status.setText("Đã ghép nối. Lần sau app tự kết nối.");}
                                catch(Exception e){status.setText("Đã xác thực, nhưng không lưu được mã an toàn.");}
                                loginWeb();networkPanel.setVisibility(View.GONE);
                            }});
                        }catch(Exception e){runOnUiThread(new Runnable(){public void run(){if(!destroyed)status.setText("Mã chưa đúng hoặc ESP32 mất kết nối. Thử lại.");}});}
                    }}).start();
                }
            }).show();
    }
    private boolean portalAllowed(Uri u){
        return u!=null&&"http".equals(u.getScheme())&&"192.168.4.1".equals(u.getHost())&&(u.getPort()==-1||u.getPort()==80)&&u.getUserInfo()==null;
    }
    private void wifiMenu(){
        final String[] options={"Bật chế độ cấu hình trên Andy","Mở cài đặt Wi-Fi điện thoại","Mở trang cấu hình 192.168.4.1","Tìm lại Andy sau khi đổi mạng"};
        new AlertDialog.Builder(this).setTitle("Đổi Wi-Fi").setItems(options,new android.content.DialogInterface.OnClickListener(){
            public void onClick(android.content.DialogInterface d,int w){
                if(w==0){
                    if(host.isEmpty()){status.setText("Cần kết nối Andy trước; nếu offline giữ BOOT khi máy đang chạy.");return;}
                    web.evaluateJavascript("var b=document.getElementById('wifisetup');if(b&&!b.disabled)b.click();",null);
                }else if(w==1){try{startActivity(new Intent(Settings.ACTION_WIFI_SETTINGS));}catch(Exception e){status.setText("Mở cài đặt Wi-Fi của điện thoại.");}}
                else if(w==2)showPortal();
                else startDiscovery();
            }
        }).show();
    }
    private void showPortal(){
        final WebView portal=new WebView(this);
        portal.setMinimumHeight(dp(360));
        portal.getSettings().setJavaScriptEnabled(true);
        portal.getSettings().setAllowFileAccess(false);
        portal.getSettings().setAllowContentAccess(false);
        portal.getSettings().setDomStorageEnabled(false);
        portal.getSettings().setCacheMode(WebSettings.LOAD_NO_CACHE);
        portal.setWebViewClient(new WebViewClient(){
            @Override public boolean shouldOverrideUrlLoading(WebView v,WebResourceRequest r){return !portalAllowed(r.getUrl());}
            @Override public boolean shouldOverrideUrlLoading(WebView v,String url){return !portalAllowed(Uri.parse(url));}
            @Override public WebResourceResponse shouldInterceptRequest(WebView v,WebResourceRequest r){
                return portalAllowed(r.getUrl())?null:new WebResourceResponse("text/plain","UTF-8",new ByteArrayInputStream(new byte[0]));
            }
        });
        portal.setWebChromeClient(new WebChromeClient());
        AlertDialog dlg=new AlertDialog.Builder(this).setTitle("Cấu hình Wi-Fi XiaoZhi")
            .setMessage("Chỉ mở khi điện thoại đã nối Wi-Fi Xiaozhi của ESP32.")
            .setView(portal).setPositiveButton("Đóng",null).create();
        dlg.setOnDismissListener(new android.content.DialogInterface.OnDismissListener(){public void onDismiss(android.content.DialogInterface d){portal.stopLoading();portal.destroy();}});
        dlg.show();portal.loadUrl("http://192.168.4.1/");
    }
    private void connect(){probeCandidate(address.getText().toString().trim(),"",true,false);}
    @Override public void onCreate(Bundle state){
        super.onCreate(state);
        getWindow().setStatusBarColor(BG);getWindow().setNavigationBarColor(BG);
        LinearLayout page=new LinearLayout(this);page.setOrientation(LinearLayout.VERTICAL);page.setBackgroundColor(BG);
        page.setOnApplyWindowInsetsListener(new View.OnApplyWindowInsetsListener(){
            @Override public WindowInsets onApplyWindowInsets(View v,WindowInsets insets){
                v.setPadding(insets.getSystemWindowInsetLeft(),insets.getSystemWindowInsetTop(),
                    insets.getSystemWindowInsetRight(),insets.getSystemWindowInsetBottom());
                return insets;
            }
        });
        LinearLayout top=new LinearLayout(this);top.setOrientation(LinearLayout.VERTICAL);
        top.setPadding(dp(12),dp(4),dp(12),dp(4));top.setBackgroundColor(SURFACE);
        LinearLayout header=new LinearLayout(this);header.setGravity(android.view.Gravity.CENTER_VERTICAL);
        TextView title=text("Andy Home",18,INK);title.setTypeface(null,android.graphics.Typeface.BOLD);
        header.addView(title,new LinearLayout.LayoutParams(0,dp(40),1));
        Button network=button("Kết nối ⚙");header.addView(network,new LinearLayout.LayoutParams(-2,dp(42)));
        top.addView(header);
        networkPanel=new LinearLayout(this);networkPanel.setOrientation(LinearLayout.VERTICAL);
        network.setOnClickListener(new View.OnClickListener(){public void onClick(View v){networkPanel.setVisibility(networkPanel.getVisibility()==View.VISIBLE?View.GONE:View.VISIBLE);}});
        LinearLayout row=new LinearLayout(this);row.setOrientation(LinearLayout.HORIZONTAL);row.setGravity(android.view.Gravity.CENTER_VERTICAL);
        address=new EditText(this);address.setSingleLine(true);address.setTextSize(15);address.setTextColor(INK);
        address.setHintTextColor(MUTED);address.setHint("IP ESP32");
        address.setInputType(InputType.TYPE_CLASS_TEXT|InputType.TYPE_TEXT_VARIATION_URI);
        address.setText(getPreferences(MODE_PRIVATE).getString("last_ip",""));
        address.setImeOptions(android.view.inputmethod.EditorInfo.IME_ACTION_GO);
        address.setOnEditorActionListener(new TextView.OnEditorActionListener(){
            @Override public boolean onEditorAction(TextView v,int id,android.view.KeyEvent event){
                if(id==android.view.inputmethod.EditorInfo.IME_ACTION_GO){connect();return true;}return false;
            }
        });
        row.addView(address,new LinearLayout.LayoutParams(0,dp(52),1));
        Button go=button("Kết nối");go.setOnClickListener(new View.OnClickListener(){@Override public void onClick(View v){connect();}});row.addView(go);
        Button reload=button("↻");reload.setContentDescription("Tải lại trang điều khiển");reload.setOnClickListener(new View.OnClickListener(){
            @Override public void onClick(View v){
                if(!host.isEmpty()){status.setText("Đang tải lại…");web.loadUrl("http://"+host+":8080/");}
            }
        });row.addView(reload,new LinearLayout.LayoutParams(dp(54),dp(48)));networkPanel.addView(row);
        status=text("Điện thoại và ESP32 cần cùng mạng Wi-Fi tin cậy.",13,MUTED);top.addView(status);
        voiceButton=button("🎙  Ra lệnh bằng giọng nói");
        voiceButton.setOnClickListener(new View.OnClickListener(){
            @Override public void onClick(View v){startVoice();}
        });
        top.addView(voiceButton,new LinearLayout.LayoutParams(-1,dp(48)));
        LinearLayout actions=new LinearLayout(this);actions.setOrientation(LinearLayout.HORIZONTAL);
        Button find=button("Tìm Andy"),pair=button("Ghép nối"),wifi=button("Đổi Wi-Fi");
        find.setOnClickListener(new View.OnClickListener(){public void onClick(View v){startDiscovery();}});
        pair.setOnClickListener(new View.OnClickListener(){public void onClick(View v){pairDialog();}});
        pair.setOnLongClickListener(new View.OnLongClickListener(){public boolean onLongClick(View v){
            new AlertDialog.Builder(MainActivity.this).setTitle("Quên mã trên app?").setNegativeButton("Hủy",null)
                .setPositiveButton("Quên",new android.content.DialogInterface.OnClickListener(){public void onClick(android.content.DialogInterface d,int w){forgetPair();}}).show();return true;
        }});
        wifi.setOnClickListener(new View.OnClickListener(){public void onClick(View v){wifiMenu();}});
        actions.addView(find,new LinearLayout.LayoutParams(0,dp(48),1));
        actions.addView(pair,new LinearLayout.LayoutParams(0,dp(48),1));
        actions.addView(wifi,new LinearLayout.LayoutParams(0,dp(48),1));
        networkPanel.addView(actions);top.addView(networkPanel);
        if(validId(pairedId()))networkPanel.setVisibility(View.GONE);
        page.addView(top,new LinearLayout.LayoutParams(-1,-2));
        web=new WebView(this);web.setBackgroundColor(BG);
        WebSettings settings=web.getSettings();settings.setUserAgentString(settings.getUserAgentString()+" AndyAndroid/3.1");settings.setJavaScriptEnabled(true);
        settings.setDomStorageEnabled(true);settings.setAllowFileAccess(false);settings.setAllowContentAccess(false);
        settings.setAllowFileAccessFromFileURLs(false);settings.setAllowUniversalAccessFromFileURLs(false);
        settings.setMixedContentMode(WebSettings.MIXED_CONTENT_NEVER_ALLOW);
        settings.setCacheMode(WebSettings.LOAD_NO_CACHE);settings.setSupportMultipleWindows(false);
        settings.setJavaScriptCanOpenWindowsAutomatically(false);
        CookieManager.getInstance().setAcceptCookie(false);CookieManager.getInstance().setAcceptThirdPartyCookies(web,false);
        WebView.setWebContentsDebuggingEnabled(false);
        web.setWebChromeClient(new WebChromeClient());
        web.setWebViewClient(new WebViewClient(){
            @Override public boolean shouldOverrideUrlLoading(WebView view,WebResourceRequest request){if(portalAllowed(request.getUrl())){wifiMenu();return true;}return !allowed(request.getUrl());}
            @Override public boolean shouldOverrideUrlLoading(WebView view,String url){if(portalAllowed(Uri.parse(url))){wifiMenu();return true;}return !allowed(Uri.parse(url));}
            @Override public WebResourceResponse shouldInterceptRequest(WebView view,WebResourceRequest request){
                if(allowed(request.getUrl()))return null;
                return new WebResourceResponse("text/plain","UTF-8",
                    new ByteArrayInputStream("Blocked".getBytes(StandardCharsets.UTF_8)));
            }
            @Override public void onPageFinished(WebView view,String url){
                if(allowed(Uri.parse(url))&&!status.getText().toString().startsWith("Lỗi")){
                    if(validToken(sessionToken)){loginWeb();status.setText("Đã lưu mã · kiểm tra trạng thái trong dashboard.");networkPanel.setVisibility(View.GONE);}
                    else {status.setText("Bấm Ghép nối và nhập mã từ Serial Monitor một lần.");networkPanel.setVisibility(View.VISIBLE);}
                }
            }
            @Override public void onReceivedError(WebView view,WebResourceRequest request,WebResourceError error){
                if(request.isForMainFrame()){status.setText("Lỗi kết nối. Kiểm tra IP, Wi-Fi và ESP32 đang chạy.");networkPanel.setVisibility(View.VISIBLE);}
            }
        });
        page.addView(web,new LinearLayout.LayoutParams(-1,0,1));
        setContentView(page);page.requestApplyInsets();
        String last=address.getText().toString().trim();
        if(validId(pairedId())&&privateIp(last))probeCandidate(last,pairedId(),false,true);else startDiscovery();
    }
    private void startVoice(){
        status.setOnClickListener(null);
        if(web==null||host.isEmpty()||!validToken(sessionToken)||!validId(deviceId)||!allowed(Uri.parse(web.getUrl()==null?"":web.getUrl()))){
            status.setText("Kết nối IP ESP32 và nhập mã truy cập trên web trước.");return;
        }
        voiceHost=host;voiceToken=sessionToken;voiceId=deviceId;
        Intent intent=new Intent(RecognizerIntent.ACTION_RECOGNIZE_SPEECH);
        intent.putExtra(RecognizerIntent.EXTRA_LANGUAGE_MODEL,RecognizerIntent.LANGUAGE_MODEL_FREE_FORM);
        intent.putExtra(RecognizerIntent.EXTRA_LANGUAGE,"vi-VN");
        intent.putExtra(RecognizerIntent.EXTRA_MAX_RESULTS,3);
        intent.putExtra(RecognizerIntent.EXTRA_PROMPT,"Ví dụ: Bật hai quạt, mở cửa và tắt máy bơm");
        try { startActivityForResult(intent,SPEECH_REQUEST); }
        catch(ActivityNotFoundException|SecurityException e){
            voiceHost="";
            status.setText("Máy chưa có dịch vụ nhận dạng giọng nói. Kiểm tra ứng dụng Google / nhập giọng nói.");
        }
    }
    @Override protected void onActivityResult(int request,int result,Intent data){
        super.onActivityResult(request,result,data);
        if(request!=SPEECH_REQUEST)return;
        final String expectedHost=voiceHost, expectedId=voiceId, expectedToken=voiceToken;
        voiceHost="";voiceId="";voiceToken="";
        if(result!=RESULT_OK||data==null){status.setText("Đã hủy hoặc chưa nhận được giọng nói.");return;}
        if(expectedHost.isEmpty()||!expectedHost.equals(host)||!expectedId.equals(deviceId)||!expectedToken.equals(sessionToken)){
            status.setText("Kết nối đã thay đổi. Hãy ra lệnh lại.");return;
        }
        ArrayList<String> phrases=data.getStringArrayListExtra(RecognizerIntent.EXTRA_RESULTS);
        if(phrases==null||phrases.isEmpty()||phrases.get(0)==null){status.setText("Chưa nghe rõ. Thử lại.");return;}
        final java.util.List<VoiceCommands.Cmd> cmds=VoiceCommands.parseBatch(phrases.get(0));
        float[] confidence=data.getFloatArrayExtra(RecognizerIntent.EXTRA_CONFIDENCE_SCORES);
        if(cmds==null||(confidence!=null&&confidence.length>0&&confidence[0]>=0&&confidence[0]<0.4f)){
            status.setText("Chưa nhận rõ lệnh: "+phrases.get(0));return;
        }
        for(int i=1;i<phrases.size();i++){
            java.util.List<VoiceCommands.Cmd> other=VoiceCommands.parseBatch(phrases.get(i));
            if(other!=null&&!other.equals(cmds)){status.setText("Có nhiều lệnh khác nhau. Hãy nói lại rõ hơn.");return;}
        }
        sendVoiceCommands(cmds,expectedHost,expectedId,expectedToken);
    }
    private String voiceQuery(VoiceCommands.Cmd cmd){
        switch(cmd){
            case FAN1_ON:return "op=set&device=fan1&state=on";
            case FAN1_OFF:return "op=set&device=fan1&state=off";
            case FAN2_ON:return "op=set&device=fan2&state=on";
            case FAN2_OFF:return "op=set&device=fan2&state=off";
            case PUMP_ON:return "op=set&device=pump&state=on";
            case PUMP_OFF:return "op=set&device=pump&state=off";
            case DOOR_OPEN:return "op=door&state=open";
            case DOOR_CLOSE:return "op=door&state=closed";
            case ALL_OFF:return "op=off";
            case BEEP:return "op=beep";
            default:throw new IllegalArgumentException("Unknown command");
        }
    }
    private boolean sameConnection(String ip,String id,String token){
        return ip.equals(host)&&id.equals(deviceId)&&token.equals(sessionToken)&&!destroyed;
    }
    private void sendVoiceCommands(java.util.List<VoiceCommands.Cmd> cmds,String ip,String id,String token){
        voiceButton.setEnabled(false);status.setText("Đang gửi "+cmds.size()+" lệnh…");
        new Thread(new Runnable(){public void run(){
            String batch=java.util.UUID.randomUUID().toString().replace("-","").substring(0,12);
            StringBuilder details=new StringBuilder();
            int ok=0,rejected=0,unknown=0,skipped=0;
            boolean stop=false;
            try{
                JSONObject info=probe(ip,"/api/info","");
                if(!id.equals(info.optString("id"))||!"andy-home-v2".equals(info.optString("product"))||
                    !sameConnection(ip,id,token))
                    throw new java.io.IOException("Kết nối đã thay đổi");
            }catch(Exception e){stop=true;}
            for(VoiceCommands.Cmd cmd:cmds){
                if(stop||!sameConnection(ip,id,token)){
                    ++skipped;details.append("\n– ").append(cmd.label).append(": chưa gửi");continue;
                }
                try{
                    requestJson(ip,"/api/command?"+voiceQuery(cmd)+"&batch="+batch,token,true);
                    ++ok;details.append("\n✓ ").append(cmd.label).append(": ESP32 đã nhận");
                }catch(HttpFailure e){
                    if(e.code==409||e.code==400){++rejected;details.append("\n× ").append(cmd.label).append(": ").append(e.getMessage());}
                    else {++unknown;stop=true;details.append("\n? ").append(cmd.label).append(": chưa xác nhận; dừng nhóm lệnh");}
                }catch(Exception e){
                    ++unknown;stop=true;details.append("\n? ").append(cmd.label).append(": chưa xác nhận; dừng nhóm lệnh");
                }
            }
            final String summary=ok+"/"+cmds.size()+" lệnh được ESP32 chấp nhận · "+rejected+" từ chối · "+unknown+" chưa rõ · "+skipped+" chưa gửi.";
            final String outcome=summary+details.toString();
            runOnUiThread(new Runnable(){public void run(){if(destroyed)return;voiceButton.setEnabled(true);status.setText(summary+" Chạm để xem chi tiết.");
                status.setOnClickListener(new View.OnClickListener(){public void onClick(View v){
                    new AlertDialog.Builder(MainActivity.this).setTitle("Kết quả lệnh giọng nói").setMessage(outcome).setPositiveButton("Đóng",null).show();
                }});
                if(sameConnection(ip,id,token)&&allowed(Uri.parse(web.getUrl()==null?"":web.getUrl())))
                    web.evaluateJavascript("if(typeof navigate==='function'&&document.getElementById('activity'))navigate('activity');if(typeof refresh==='function')refresh()",null);
            }});
        }}).start();
    }
    @Override protected void onDestroy(){
        destroyed=true;++sequence;handler.removeCallbacksAndMessages(null);stopDiscovery();
        if(web!=null){web.stopLoading();web.destroy();}super.onDestroy();
    }
}

