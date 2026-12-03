package io.lupine.btssh;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothSocket;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.IBinder;
import android.util.Log;

import java.io.Closeable;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.reflect.Method;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.util.UUID;

/**
 * Bridges a loopback TCP port to the box's RFCOMM channels.
 *
 * <p>The SSH client on this phone (Termux, ConnectBot, anything) connects to
 * 127.0.0.1:port and speaks ordinary ssh; every accepted connection is carried
 * to the box over Bluetooth instead. All the ssh work is done by the box's own
 * sshd, so this app holds no ssh implementation, no keys and no terminal.
 *
 * <p>One RFCOMM channel per accepted connection, walking a small range, because
 * the kernel on the box allows a single connection per channel per peer.
 */
public class BridgeService extends Service {

    static final String TAG = "btssh";
    static final String ACTION_STOP = "io.lupine.btssh.STOP";
    static final String EXTRA_MAC = "mac";
    static final String EXTRA_PORT = "port";
    static final String EXTRA_CHANNEL = "channel";
    private static final int NOTIF_ID = 1;
    private static final String CHANNEL_ID = "btssh";

    /** Serial Port Profile; only used if the box publishes an SDP record. */
    private static final UUID SPP = UUID.fromString("00001101-0000-1000-8000-00805f9b34fb");

    /** Read by the activity to show what is happening. */
    static volatile boolean running = false;
    static volatile int connections = 0;
    static volatile long bytes = 0;
    static volatile String lastError = null;

    private ServerSocket server;
    private Thread acceptor;
    private String mac;
    private int port = 2222;
    private int baseChannel = 22;

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent != null && ACTION_STOP.equals(intent.getAction())) {
            stopSelf();
            return START_NOT_STICKY;
        }
        if (running) {
            return START_STICKY;
        }
        mac = intent != null ? intent.getStringExtra(EXTRA_MAC) : null;
        port = intent != null ? intent.getIntExtra(EXTRA_PORT, 2222) : 2222;
        baseChannel = intent != null ? intent.getIntExtra(EXTRA_CHANNEL, 22) : 22;
        if (mac == null) {
            lastError = "no device selected";
            stopSelf();
            return START_NOT_STICKY;
        }

        startInForeground();
        running = true;
        acceptor = new Thread(this::acceptLoop, "btssh-accept");
        acceptor.start();
        return START_STICKY;
    }

    @Override
    public void onDestroy() {
        running = false;
        closeQuietly(server);
        if (acceptor != null) {
            acceptor.interrupt();
        }
        super.onDestroy();
    }

    private void startInForeground() {
        NotificationManager nm = getSystemService(NotificationManager.class);
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            NotificationChannel ch = new NotificationChannel(CHANNEL_ID,
                    getString(R.string.notif_channel), NotificationManager.IMPORTANCE_LOW);
            nm.createNotificationChannel(ch);
        }
        Notification.Builder b = Build.VERSION.SDK_INT >= Build.VERSION_CODES.O
                ? new Notification.Builder(this, CHANNEL_ID)
                : new Notification.Builder(this);
        Notification n = b.setContentTitle(getString(R.string.notif_title))
                .setContentText(getString(R.string.notif_text, port))
                .setSmallIcon(android.R.drawable.stat_sys_data_bluetooth)
                .setOngoing(true)
                .build();
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            startForeground(NOTIF_ID, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE);
        } else {
            startForeground(NOTIF_ID, n);
        }
    }

    private void acceptLoop() {
        try {
            ServerSocket s = new ServerSocket();
            s.setReuseAddress(true);
            s.bind(new InetSocketAddress(InetAddress.getByName("127.0.0.1"), port));
            server = s;
            lastError = null;
            while (running) {
                Socket local = s.accept();
                new Thread(() -> handle(local), "btssh-conn").start();
            }
        } catch (Exception e) {
            if (running) {
                lastError = "listen: " + e.getMessage();
                Log.w(TAG, "accept loop stopped", e);
            }
        } finally {
            running = false;
        }
    }

    private void handle(Socket local) {
        BluetoothSocket bt = null;
        try {
            bt = openBluetooth();
            connections++;
            splice(local, bt);
        } catch (Exception e) {
            lastError = "connect: " + e.getMessage();
            Log.w(TAG, "connection failed", e);
            closeQuietly(local);
            closeQuietly(bt);
        }
    }

    /**
     * Open an RFCOMM channel to the box.
     *
     * <p>The box publishes no SDP record (its BlueZ has no local SDP server
     * reachable from sdptool), so the channel number is dialled directly.
     * createRfcommSocket(int) is a hidden method - the one every SPP terminal
     * app uses - hence reflection. The SDP path is tried afterwards so this
     * keeps working if the box ever advertises the service.
     */
    private BluetoothSocket openBluetooth() throws Exception {
        BluetoothAdapter adapter = BluetoothAdapter.getDefaultAdapter();
        if (adapter == null) {
            throw new IllegalStateException("no Bluetooth adapter");
        }
        try {
            if (adapter.isDiscovering()) {
                adapter.cancelDiscovery();
            }
        } catch (SecurityException e) {
            // BLUETOOTH_SCAN not granted. Dialling a channel does not need
            // discovery, so this must never be the reason a session fails.
            Log.w(TAG, "discovery state unavailable, carrying on", e);
        }
        BluetoothDevice dev = adapter.getRemoteDevice(mac);

        // Every attempt is recorded, not just the last one: when a dial fails
        // the message on screen is the only diagnostic there is.
        StringBuilder why = new StringBuilder();
        for (int ch = baseChannel; ch < baseChannel + 4; ch++) {
            for (String name : new String[]{"createRfcommSocket", "createInsecureRfcommSocket"}) {
                try {
                    Method m = null;
                    try {
                        m = dev.getClass().getMethod(name, int.class);
                    } catch (NoSuchMethodException hidden) {
                        // Hidden API: getMethod only sees public methods.
                        m = dev.getClass().getDeclaredMethod(name, int.class);
                        m.setAccessible(true);
                    }
                    BluetoothSocket s = (BluetoothSocket) m.invoke(dev, ch);
                    s.connect();
                    return s;
                } catch (Exception e) {
                    why.append(" ch").append(ch).append('.').append(name)
                            .append(": ").append(e.getClass().getSimpleName());
                    if (e.getMessage() != null) {
                        why.append(' ').append(e.getMessage());
                    }
                    why.append(';');
                }
            }
        }
        try {
            BluetoothSocket s = dev.createRfcommSocketToServiceRecord(SPP);
            s.connect();
            return s;
        } catch (Exception e) {
            why.append(" sdp: ").append(e.getClass().getSimpleName());
            if (e.getMessage() != null) {
                why.append(' ').append(e.getMessage());
            }
        }
        throw new IllegalStateException(why.toString());
    }

    /** Copy both directions; when either finishes, give the other a moment, then close. */
    private void splice(Socket local, BluetoothSocket bt) {
        Thread up = null;
        Thread down = null;
        try {
            InputStream fromLocal = local.getInputStream();
            OutputStream toLocal = local.getOutputStream();
            InputStream fromBt = bt.getInputStream();
            OutputStream toBt = bt.getOutputStream();
            up = new Thread(() -> pump(fromLocal, toBt), "btssh-up");
            down = new Thread(() -> pump(fromBt, toLocal), "btssh-down");
            up.start();
            down.start();
            while (up.isAlive() && down.isAlive()) {
                Thread.sleep(50);
            }
            closeQuietly(local);
            closeQuietly(bt);
            up.join(1000);
            down.join(1000);
        } catch (Exception e) {
            lastError = "bridge: " + e.getMessage();
        } finally {
            closeQuietly(local);
            closeQuietly(bt);
        }
    }

    private void pump(InputStream in, OutputStream out) {
        byte[] buf = new byte[8192];
        try {
            int n;
            while ((n = in.read(buf)) > 0) {
                out.write(buf, 0, n);
                out.flush();
                bytes += n;
            }
        } catch (Exception ignored) {
            // A closed socket is the normal end of a session.
        }
    }

    private static void closeQuietly(Closeable c) {
        try {
            if (c != null) {
                c.close();
            }
        } catch (Exception ignored) {
        }
    }
}
