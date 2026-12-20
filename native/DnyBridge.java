import android.content.*;
import android.content.pm.*;
import android.os.*;
import android.graphics.*;
import android.graphics.drawable.Drawable;
import android.util.Base64;
import java.io.*;
import java.lang.reflect.Method;

// One command per app_process invocation. No APK, resident service or network listener.
public class DnyBridge {
    static void icons(String[] args)throws Exception {
        Looper.prepareMainLooper();
        Class<?> type=Class.forName("android.app.ActivityThread");
        Object thread=type.getMethod("systemMain").invoke(null);
        Context c=(Context)type.getMethod("getSystemContext").invoke(thread);
        PackageManager pm=c.getPackageManager();
        for(int i=1;i<args.length;i++)try {
            Drawable d=pm.getApplicationIcon(args[i]);
            Bitmap b=Bitmap.createBitmap(64,64,Bitmap.Config.ARGB_8888);
            d.setBounds(0,0,64,64); d.draw(new Canvas(b));
            ByteArrayOutputStream out=new ByteArrayOutputStream();
            b.compress(Bitmap.CompressFormat.PNG,100,out);
            System.out.println(args[i]+" "+Base64.encodeToString(out.toByteArray(),Base64.NO_WRAP));b.recycle();
        }catch(Exception ignored){}
    }
    public static void main(String[] args)throws Exception{
        if(args[0].equals("icons")){icons(args);return;}
        if(args[0].equals("ping")){System.out.print("OK");return;}
        IBinder binder=(IBinder)Class.forName("android.os.ServiceManager").getMethod("getService",String.class).invoke(null,"clipboard");
        Object service=Class.forName("android.content.IClipboard$Stub").getMethod("asInterface",IBinder.class).invoke(null,binder);
        boolean get=args[0].equals("get");
        for(Method m:Class.forName("android.content.IClipboard").getMethods()){
            if(!m.getName().equals(get?"getPrimaryClip":"setPrimaryClip"))continue;
            Class<?>[] types=m.getParameterTypes();Object[] params=new Object[types.length];boolean first=true;
            for(int j=0;j<types.length;j++){
                if(types[j]==ClipData.class){
                    String text=new BufferedReader(new InputStreamReader(System.in)).readLine();
                    params[j]=ClipData.newPlainText("Dny",new String(Base64.decode(text,0),"UTF-8"));
                }else if(types[j]==String.class){params[j]=first?"com.android.shell":null;first=false;}
                else if(types[j]==int.class)params[j]=0;
            }
            ClipData data=(ClipData)m.invoke(service,params);
            if(get){
                if(data==null||data.getItemCount()==0||data.getItemAt(0).getText()==null)throw new IOException("No clipboard text");
                System.out.print(data.getItemAt(0).getText());
            }else System.out.print("OK");
            return;
        }
        throw new IOException("Clipboard interface unavailable");
    }
}
