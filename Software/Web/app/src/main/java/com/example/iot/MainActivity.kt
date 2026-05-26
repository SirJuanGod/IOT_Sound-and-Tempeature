package com.example.iot

import android.Manifest
import android.content.pm.PackageManager
import android.media.AudioFormat
import android.media.AudioRecord
import android.media.MediaRecorder
import android.os.Build
import android.os.Bundle
import android.util.Log
import android.widget.Toast
import androidx.appcompat.app.AppCompatActivity
import androidx.core.app.ActivityCompat
import androidx.core.content.ContextCompat
import com.example.iot.databinding.ActivityMainBinding
import org.eclipse.paho.client.mqttv3.*
import org.eclipse.paho.client.mqttv3.persist.MemoryPersistence
import kotlin.math.log10

class MainActivity : AppCompatActivity() {

    private lateinit var binding: ActivityMainBinding
    private var mqttClient: MqttClient? = null
    private var isRecording = false
    private var audioRecord: AudioRecord? = null
    
    private val TAG = "MainActivity"
    private val sampleRate = 44100
    private val bufferSize = AudioRecord.getMinBufferSize(
        sampleRate, 
        AudioFormat.CHANNEL_IN_MONO, 
        AudioFormat.ENCODING_PCM_16BIT
    )

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        Log.d(TAG, "onCreate: Iniciando app")
        try {
            binding = ActivityMainBinding.inflate(layoutInflater)
            setContentView(binding.root)
            setupListeners()
            checkPermissions()
        } catch (e: Exception) {
            Log.e(TAG, "Error en onCreate", e)
            Toast.makeText(this, "Error al iniciar: ${e.message}", Toast.LENGTH_LONG).show()
        }
    }

    private fun setupListeners() {
        binding.btnStartStop.setOnClickListener {
            if (isRecording) stopRecording() else startRecording()
        }

        binding.btnConnectMqtt.setOnClickListener {
            if (mqttClient?.isConnected == true) {
                disconnectMqtt()
            } else {
                connectMqtt()
            }
        }
    }

    private fun checkPermissions() {
        val permissions = mutableListOf(Manifest.permission.RECORD_AUDIO)
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            permissions.add(Manifest.permission.POST_NOTIFICATIONS)
        }
        
        val toRequest = permissions.filter {
            ContextCompat.checkSelfPermission(this, it) != PackageManager.PERMISSION_GRANTED
        }

        if (toRequest.isNotEmpty()) {
            ActivityCompat.requestPermissions(this, toRequest.toTypedArray(), 100)
        }
    }

    private fun startRecording() {
        if (ActivityCompat.checkSelfPermission(this, Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            Toast.makeText(this, "Permiso de audio denegado", Toast.LENGTH_SHORT).show()
            return
        }

        try {
            audioRecord = AudioRecord(
                MediaRecorder.AudioSource.MIC,
                sampleRate,
                AudioFormat.CHANNEL_IN_MONO,
                AudioFormat.ENCODING_PCM_16BIT,
                bufferSize
            )
            
            audioRecord?.startRecording()
            isRecording = true
            binding.btnStartStop.text = "Detener Medidor"
            
            Thread {
                val buffer = ShortArray(bufferSize)
                while (isRecording) {
                    val read = audioRecord?.read(buffer, 0, bufferSize) ?: 0
                    if (read > 0) {
                        var sum = 0.0
                        for (i in 0 until read) sum += buffer[i] * buffer[i]
                        val amplitude = Math.sqrt(sum / read)
                        val db = if (amplitude > 0) 20 * log10(amplitude) else 0.0
                        
                        runOnUiThread {
                            binding.tvDbValue.text = String.format("%.1f", db)
                            binding.progressDb.progress = db.toInt().coerceIn(0, 100)
                            if (db > 10) publishMqtt(db)
                        }
                    }
                }
            }.start()
        } catch (e: Exception) {
            Log.e(TAG, "Error al iniciar grabación", e)
        }
    }

    private fun stopRecording() {
        isRecording = false
        audioRecord?.stop()
        audioRecord?.release()
        audioRecord = null
        binding.btnStartStop.text = "Iniciar Medidor"
    }

    private fun connectMqtt() {
        // Obtenemos la URL y limpiamos espacios accidentales
        var serverUri = binding.etBrokerUrl.text.toString().trim()
        val clientId = "AndroidClient_${System.currentTimeMillis()}"
        
        // MAPEAMOS mqtt:// a tcp:// para que la librería Paho sea compatible
        if (serverUri.startsWith("mqtt://")) {
            serverUri = serverUri.replaceFirst("mqtt://", "tcp://")
        } else if (serverUri.startsWith("mqtts://")) {
            serverUri = serverUri.replaceFirst("mqtts://", "ssl://")
        }
        
        if (serverUri.isEmpty() || (!serverUri.startsWith("tcp://") && !serverUri.startsWith("ssl://"))) {
            Toast.makeText(this, "URL inválida (use mqtt:// o tcp://)", Toast.LENGTH_SHORT).show()
            return
        }

        Thread {
            try {
                Log.d(TAG, "Conectando a: '$serverUri'")
                mqttClient = MqttClient(serverUri, clientId, MemoryPersistence())
                val options = MqttConnectOptions()
                options.isAutomaticReconnect = true
                options.isCleanSession = true
                options.connectionTimeout = 15

                mqttClient?.connect(options)
                
                runOnUiThread {
                    binding.statusIndicator.setBackgroundResource(R.drawable.status_dot_green)
                    binding.btnConnectMqtt.text = "Desconectar MQTT"
                    Toast.makeText(this@MainActivity, "Conectado exitosamente", Toast.LENGTH_SHORT).show()
                }
            } catch (e: MqttException) {
                Log.e(TAG, "Error MQTT (Código ${e.reasonCode}): ${e.message}", e)
                runOnUiThread {
                    val msg = if (e.reasonCode.toInt() == 0) "No se encontró el host" else e.message
                    Toast.makeText(this@MainActivity, "Error de red: $msg", Toast.LENGTH_LONG).show()
                }
            } catch (e: Exception) {
                Log.e(TAG, "Error inesperado", e)
            }
        }.start()
    }

    private fun disconnectMqtt() {
        Thread {
            try {
                mqttClient?.disconnect()
                mqttClient = null
                runOnUiThread {
                    binding.statusIndicator.setBackgroundResource(R.drawable.status_dot_red)
                    binding.btnConnectMqtt.text = "Conectar MQTT"
                    Toast.makeText(this, "Desconectado", Toast.LENGTH_SHORT).show()
                }
            } catch (e: Exception) {
                Log.e(TAG, "Error al desconectar", e)
            }
        }.start()
    }

    private fun publishMqtt(db: Double) {
        if (mqttClient?.isConnected == true) {
            try {
                val topic = binding.etTopic.text.toString().trim()
                val message = MqttMessage(String.format("%.2f", db).toByteArray())
                message.qos = 0
                mqttClient?.publish(topic, message)
            } catch (e: Exception) {
                Log.e(TAG, "Error al publicar", e)
            }
        }
    }

    override fun onDestroy() {
        super.onDestroy()
        stopRecording()
        try {
            mqttClient?.disconnect()
        } catch (e: Exception) { }
    }
}
