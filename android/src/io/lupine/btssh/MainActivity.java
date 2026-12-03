package io.lupine.btssh;

import android.Manifest;
import android.app.Activity;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.EditText;
import android.widget.Spinner;
import android.widget.TextView;
import android.widget.Toast;

import java.util.ArrayList;
import java.util.List;

/** Pick the box, start the bridge, then ssh to 127.0.0.1 from any ssh client. */
public class MainActivity extends Activity {

    private static final int REQ_PERMISSIONS = 1;
    private static final String PREFS = "btssh";

    private final List<BluetoothDevice> devices = new ArrayList<>();
    private Spinner spinner;
    private EditText portView;
    private EditText channelView;
    private TextView status;
    private SharedPreferences prefs;
    private final Handler ticker = new Handler(Looper.getMainLooper());

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        setContentView(R.layout.activity_main);
        prefs = getSharedPreferences(PREFS, MODE_PRIVATE);

        spinner = findViewById(R.id.devices);
        portView = findViewById(R.id.port);
        channelView = findViewById(R.id.channel);
        status = findViewById(R.id.status);

        Button start = findViewById(R.id.start);
        Button stop = findViewById(R.id.stop);
        start.setOnClickListener(v -> startBridge());
        stop.setOnClickListener(v -> stopBridge());

        portView.setText(String.valueOf(prefs.getInt("port", 2222)));
        channelView.setText(String.valueOf(prefs.getInt("channel", 22)));

        askPermissions();
        ticker.postDelayed(this::refresh, 500);
    }

    @Override
    protected void onDestroy() {
        ticker.removeCallbacksAndMessages(null);
        super.onDestroy();
    }

    private void askPermissions() {
        List<String> want = new ArrayList<>();
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S
                && checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT)
                != PackageManager.PERMISSION_GRANTED) {
            want.add(Manifest.permission.BLUETOOTH_CONNECT);
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S
                && checkSelfPermission(Manifest.permission.BLUETOOTH_SCAN)
                != PackageManager.PERMISSION_GRANTED) {
            want.add(Manifest.permission.BLUETOOTH_SCAN);
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU
                && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS)
                != PackageManager.PERMISSION_GRANTED) {
            want.add(Manifest.permission.POST_NOTIFICATIONS);
        }
        if (!want.isEmpty()) {
            requestPermissions(want.toArray(new String[0]), REQ_PERMISSIONS);
        } else {
            loadDevices();
        }
    }

    @Override
    public void onRequestPermissionsResult(int code, String[] perms, int[] granted) {
        super.onRequestPermissionsResult(code, perms, granted);
        loadDevices();
    }

    private void loadDevices() {
        devices.clear();
        List<String> labels = new ArrayList<>();
        BluetoothAdapter adapter = BluetoothAdapter.getDefaultAdapter();
        if (adapter == null || (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S
                && checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT)
                != PackageManager.PERMISSION_GRANTED)) {
            labels.add(getString(R.string.need_permission));
        } else {
            String wantMac = prefs.getString("mac", null);
            int selected = 0;
            for (BluetoothDevice d : adapter.getBondedDevices()) {
                devices.add(d);
                String label = d.getName() + "\n" + d.getAddress();
                labels.add(label);
                if (d.getAddress().equals(wantMac)) {
                    selected = devices.size() - 1;
                }
            }
            if (devices.isEmpty()) {
                labels.add(getString(R.string.no_devices));
            }
            spinner.setAdapter(new ArrayAdapter<>(this,
                    android.R.layout.simple_spinner_dropdown_item, labels));
            spinner.setSelection(selected);
        }
        if (devices.isEmpty()) {
            spinner.setAdapter(new ArrayAdapter<>(this,
                    android.R.layout.simple_spinner_dropdown_item, labels));
        }
    }

    private void startBridge() {
        if (devices.isEmpty()) {
            Toast.makeText(this, R.string.no_devices, Toast.LENGTH_LONG).show();
            return;
        }
        BluetoothDevice dev = devices.get(spinner.getSelectedItemPosition());
        int port = parseInt(portView, 2222);
        int channel = parseInt(channelView, 22);
        prefs.edit()
                .putString("mac", dev.getAddress())
                .putInt("port", port)
                .putInt("channel", channel)
                .apply();

        Intent i = new Intent(this, BridgeService.class);
        i.putExtra(BridgeService.EXTRA_MAC, dev.getAddress());
        i.putExtra(BridgeService.EXTRA_PORT, port);
        i.putExtra(BridgeService.EXTRA_CHANNEL, channel);
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            startForegroundService(i);
        } else {
            startService(i);
        }
        ticker.postDelayed(this::refresh, 500);
    }

    private void stopBridge() {
        Intent i = new Intent(this, BridgeService.class);
        i.setAction(BridgeService.ACTION_STOP);
        startService(i);
        stopService(new Intent(this, BridgeService.class));
        ticker.postDelayed(this::refresh, 300);
    }

    private static int parseInt(EditText v, int fallback) {
        try {
            return Integer.parseInt(v.getText().toString().trim());
        } catch (NumberFormatException e) {
            return fallback;
        }
    }

    private void refresh() {
        int port = parseInt(portView, 2222);
        StringBuilder sb = new StringBuilder();
        if (BridgeService.running) {
            sb.append("Running. ")
                    .append(BridgeService.connections)
                    .append(" connection(s), ")
                    .append(BridgeService.bytes / 1024)
                    .append(" kB carried.\n\n")
                    .append(getString(R.string.hint_howto, port));
            if (BridgeService.lastError != null) {
                sb.append("\n\nLast error: ").append(BridgeService.lastError);
            }
        } else {
            sb.append(getString(R.string.hint_idle));
            if (BridgeService.lastError != null) {
                sb.append("\n\nLast error: ").append(BridgeService.lastError);
            }
        }
        status.setText(sb.toString());
        ticker.postDelayed(this::refresh, 1000);
    }
}
