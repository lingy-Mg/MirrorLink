import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.drawable.Drawable;
import android.util.Base64;
import java.io.ByteArrayOutputStream;
import java.lang.reflect.Method;
import java.util.List;

// Read-only, on-demand app_process helper. No application or service is installed.
public final class MirrorLinkPackages {
    private static String clean(Object value) {
        return String.valueOf(value == null ? "" : value).replace('\t', ' ').replace('\n', ' ').replace('\r', ' ');
    }
    public static void main(String[] args) throws Exception {
        android.os.Looper.prepareMainLooper();
        Class<?> threadClass = Class.forName("android.app.ActivityThread");
        Object thread = threadClass.getMethod("systemMain").invoke(null);
        Context context = (Context) threadClass.getMethod("getSystemContext").invoke(thread);
        Class<?> activityManager = Class.forName("android.app.ActivityManager");
        int user = (Integer) activityManager.getMethod("getCurrentUser").invoke(null);
        Class<?> handleClass = Class.forName("android.os.UserHandle");
        Object handle = handleClass.getMethod("of", int.class).invoke(null, user);
        Method create = Context.class.getMethod("createContextAsUser", handleClass, int.class);
        context = (Context) create.invoke(context, handle, 0);
        PackageManager pm = context.getPackageManager();
        if (args.length > 0 && args[0].equals("icons")) {
            if (args.length < 3 || Integer.parseInt(args[1]) != user) throw new IllegalStateException("Current user changed");
            System.out.println("MLICON1\t" + user);
            for (int i = 2; i < args.length && i < 26; ++i) {
                try {
                    // Let Android resolve adaptive/vector/split APK and vendor resources.
                    Drawable icon = pm.getApplicationIcon(args[i]);
                    Bitmap bitmap = Bitmap.createBitmap(96, 96, Bitmap.Config.ARGB_8888);
                    icon.setBounds(0, 0, 96, 96);
                    icon.draw(new Canvas(bitmap));
                    ByteArrayOutputStream bytes = new ByteArrayOutputStream();
                    bitmap.compress(Bitmap.CompressFormat.PNG, 100, bytes);
                    bitmap.recycle();
                    System.out.println(args[i] + "\t" + Base64.encodeToString(bytes.toByteArray(), Base64.NO_WRAP));
                } catch (Throwable ignored) {
                    System.out.println(args[i] + "\t-");
                }
            }
            return;
        }
        List<PackageInfo> packages = pm.getInstalledPackages(PackageManager.MATCH_DISABLED_COMPONENTS);
        System.out.println("MLPKG1\t" + user);
        for (PackageInfo p : packages) {
            ApplicationInfo a = p.applicationInfo;
            if (a == null) continue;
            String label = p.packageName;
            try { label = clean(a.loadLabel(pm)); } catch (Throwable ignored) {}
            boolean system = (a.flags & ApplicationInfo.FLAG_SYSTEM) != 0;
            System.out.println(clean(p.packageName) + "\t" + label + "\t" + clean(p.versionName)
                    + "\t" + (system ? "1" : "0") + "\t" + (a.enabled ? "0" : "1") + "\t" + p.lastUpdateTime);
        }
    }
}
