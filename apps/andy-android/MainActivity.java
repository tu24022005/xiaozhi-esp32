package vn.andy.smarthome;

import android.app.Activity;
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
    private final int BG=Color.rgb(9,26,32), SURFACE=Color.rgb(20,44,52),
        INK=Color.rgb(238,251,247), MUTED=Color.rgb(164,192,193), GREEN=Color.rgb(37,119,87);
    private WebView web;
    private EditText address;
    private TextView status;
    private volatile String host="";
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
    private void connect(){
        String ip=address.getText().toString().trim();
        if(!privateIp(ip)){status.setText("Nhập đúng IPv4 nội bộ của ESP32, không nhập http:// hay cổng.");return;}
        host=ip;getPreferences(MODE_PRIVATE).edit().putString("last_ip",ip).apply();
        InputMethodManager keyboard=(InputMethodManager)getSystemService(Context.INPUT_METHOD_SERVICE);
        if(keyboard!=null)keyboard.hideSoftInputFromWindow(address.getWindowToken(),0);
        web.stopLoading();status.setText("Đang kết nối tới "+host+":8080 …");
        web.clearHistory();web.loadUrl("http://"+host+":8080/");
    }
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
        top.setPadding(dp(16),dp(12),dp(16),dp(10));top.setBackgroundColor(SURFACE);
        TextView title=text("Andy Smart Home",23,INK);title.setTypeface(null,android.graphics.Typeface.BOLD);top.addView(title);
        top.addView(text("ESP32-S3 · Điều khiển qua Wi-Fi nội bộ",13,MUTED));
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
        });row.addView(reload,new LinearLayout.LayoutParams(dp(54),dp(48)));top.addView(row);
        status=text("Điện thoại và ESP32 cần cùng mạng Wi-Fi tin cậy.",13,MUTED);top.addView(status);
        page.addView(top,new LinearLayout.LayoutParams(-1,-2));
        web=new WebView(this);web.setBackgroundColor(BG);
        WebSettings settings=web.getSettings();settings.setJavaScriptEnabled(true);
        settings.setDomStorageEnabled(false);settings.setAllowFileAccess(false);settings.setAllowContentAccess(false);
        settings.setAllowFileAccessFromFileURLs(false);settings.setAllowUniversalAccessFromFileURLs(false);
        settings.setMixedContentMode(WebSettings.MIXED_CONTENT_NEVER_ALLOW);
        settings.setCacheMode(WebSettings.LOAD_NO_CACHE);settings.setSupportMultipleWindows(false);
        settings.setJavaScriptCanOpenWindowsAutomatically(false);
        CookieManager.getInstance().setAcceptCookie(false);CookieManager.getInstance().setAcceptThirdPartyCookies(web,false);
        WebView.setWebContentsDebuggingEnabled(false);
        web.setWebViewClient(new WebViewClient(){
            @Override public boolean shouldOverrideUrlLoading(WebView view,WebResourceRequest request){return !allowed(request.getUrl());}
            @Override public boolean shouldOverrideUrlLoading(WebView view,String url){return !allowed(Uri.parse(url));}
            @Override public WebResourceResponse shouldInterceptRequest(WebView view,WebResourceRequest request){
                if(allowed(request.getUrl()))return null;
                return new WebResourceResponse("text/plain","UTF-8",
                    new ByteArrayInputStream("Blocked".getBytes(StandardCharsets.UTF_8)));
            }
            @Override public void onPageFinished(WebView view,String url){
                if(allowed(Uri.parse(url))&&!status.getText().toString().startsWith("Lỗi"))
                    status.setText("Nhập mã truy cập mới từ Serial Monitor trên trang bên dưới.");
            }
            @Override public void onReceivedError(WebView view,WebResourceRequest request,WebResourceError error){
                if(request.isForMainFrame())status.setText("Lỗi kết nối. Kiểm tra IP, Wi-Fi và ESP32 đang chạy.");
            }
        });
        page.addView(web,new LinearLayout.LayoutParams(-1,0,1));
        setContentView(page);page.requestApplyInsets();
    }
    @Override protected void onDestroy(){
        if(web!=null){web.stopLoading();web.destroy();}super.onDestroy();
    }
}
