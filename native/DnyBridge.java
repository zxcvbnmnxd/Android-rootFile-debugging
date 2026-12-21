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
    static Bitmap frame(File file,int edge)throws Exception{
        android.media.MediaMetadataRetriever r=new android.media.MediaMetadataRetriever();
        try(FileInputStream stream=new FileInputStream(file)){
            r.setDataSource(stream.getFD());
            int w=Integer.parseInt(r.extractMetadata(18)),h=Integer.parseInt(r.extractMetadata(19));
            int max=Math.max(w,h);
            if(w<=0||h<=0||max>32768)return null;
            if(Build.VERSION.SDK_INT>=27)
                return r.getScaledFrameAtTime(0,2,Math.max(1,w*edge/max),Math.max(1,h*edge/max));
            return (long)w*h<=4000000?r.getFrameAtTime(0,2):null;
        }finally{r.release();}
    }
    static Bitmap photo(File file,int edge)throws Exception{
        if(Build.VERSION.SDK_INT>=28){
            return ImageDecoder.decodeBitmap(ImageDecoder.createSource(file),(decoder,info,src)->{
                int w=info.getSize().getWidth(),h=info.getSize().getHeight();
                int max=Math.max(w,h);
                if(max>65536)throw new IllegalArgumentException();
                decoder.setAllocator(ImageDecoder.ALLOCATOR_SOFTWARE);
                if(max>edge)decoder.setTargetSize(Math.max(1,w*edge/max),Math.max(1,h*edge/max));
            });
        }
        BitmapFactory.Options opt=new BitmapFactory.Options();
        opt.inJustDecodeBounds=true;
        BitmapFactory.decodeFile(file.getPath(),opt);
        int max=Math.max(opt.outWidth,opt.outHeight);
        if(max<=0 || max>65536)return null;
        opt.inJustDecodeBounds=false;
        opt.inSampleSize=1;
        while(max/opt.inSampleSize>edge*2)opt.inSampleSize*=2;
        return BitmapFactory.decodeFile(file.getPath(),opt);
    }
    static void thumbnails(String[] args){
        int edge=Integer.parseInt(args[1]);
        if(edge<64||edge>256)return;
        for(int i=2;i<args.length;i++){
            Bitmap b=null;
            try{
                File f=new File(args[i].substring(1));
                if(!f.isAbsolute()||!f.isFile())continue;
                b=args[i].charAt(0)=='v'?frame(f,edge):photo(f,edge);
                if(b==null)continue;
                int w=b.getWidth(),h=b.getHeight(),max=Math.max(w,h);
                if(max>edge){
                    Bitmap scaled=Bitmap.createScaledBitmap(b,Math.max(1,w*edge/max),Math.max(1,h*edge/max),true);
                    if(scaled!=b)b.recycle();
                    b=scaled;
                }
                ByteArrayOutputStream out=new ByteArrayOutputStream();
                if(b.compress(Bitmap.CompressFormat.PNG,100,out))
                    System.out.println((i-2)+" "+Base64.encodeToString(out.toByteArray(),Base64.NO_WRAP));
                System.out.flush();
            }catch(Exception ignored){}finally{if(b!=null)b.recycle();}
        }
    }
    public static void main(String[] args)throws Exception{
        if(args[0].equals("thumbs")){thumbnails(args);return;}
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
