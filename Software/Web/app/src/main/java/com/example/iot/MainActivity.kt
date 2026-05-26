package com.example.iot

import android.Manifest
import android.content.pm.PackageManager
import android.media.AudioFormat
import android.media.AudioRecord
import android.media.MediaRecorder
import android.os.Bundle
import android.widget.Toast
import androidx.appcompat.app.AppCompatActivity
import androidx.core.app.ActivityCompat
import androidx.core.content.ContextCompat
import com.example.iot.databinding.ActivityMainBinding
import org.eclipse.paho.android.service.MqttAndroidClient
import org.eclipse.paho.client.mqttv3.*
import kotlin.math.log10

class MainActivity : AppCompatActivity() {

    private lateinit var binding: ActivityMainBinding
    private var mqttClient: MqttAndroidClient? = null
    
    private var isRecording = false
    private var audioRecord: AudioRecord? = null
    private val sampleRate = 44100
    private val bufferSize = AudioRecord.getMinBufferSize(sampleRate, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        binding = ActivityMainBinding.inflate(layoutInflater)
        setContentView(binding.root)

        setupListeners()
        checkPermissions()
    }

    private fun setupListeners() {
        binding.btnStartStop.setOnClickListener {
            if (isRecording) stopRecording() else startRecording()
        }

        binding.btnConnectMqtt.setOnClickListener {
            connectMqtt()
        }
    }

    private fun checkPermissions() {
        if (ContextCompat.checkSelfPermission(this, Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) {
            ActivityCompat.requestPermissions(this, arrayOf(Manifest.permission.RECORD_AUDIO), 100)
        }
    }

    private fun startRecording() {
        if (ActivityCompat.checkSelfPermission(this, Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED) return

        audioRecord = AudioRecord(MediaRecorder.AudioSource.MIC, sampleRate, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT, bufferSize)
        audioRecord?.startRecording()
        isRecording = true
        binding.btnStartStop.text = "Stop Meter"
        
        Thread {
            val buffer = ShortArray(bufferSize)
            while (isRecording) {
                val read = audioRecord?.read(buffer, 0, bufferSize) ?: 0
                if (read > 0) {
                    var sum = 0.0
                    for (i in 0 until read) sum += buffer[i] * buffer[i]
                    val amplitude = Math.sqrt(sum / read)
                    val db = 20 * log10(amplitude).coerceAtLeast(0.0)
                    
                    runOnUiThread {
                        binding.tvDbValue.text = String.format("%.1f", db)
                        binding.progressDb.progress = db.toInt()
                        publishMqtt(db)
                    }
                }
            }
        }.start()
    }

    private fun stopRecording() {
        isRecording = false
        audioRecord?.stop()
        audioRecord?.release()
        binding.btnStartStop.text = "Start Meter"
    }

    private fun connectMqtt() {
        val serverUri = binding.etBrokerUrl.text.toString()
        val clientId = "AndroidClient_${System.currentTimeMillis()}"
        mqttClient = MqttAndroidClient(applicationContext, serverUri, clientId)

        try {
            mqttClient?.connect(MqttConnectOptions(), null, object : IMqttActionListener {
                override fun onSuccess(asyncActionToken: IMqttToken?) {
                    binding.statusIndicator.setBackgroundResource(R.drawable.status_dot_green)
                    Toast.makeText(this@MainActivity, "Connected to MQTT", Toast.LENGTH_SHORT).show()
                }

                override fun onFailure(asyncActionToken: IMqttToken?, exception: Throwable?) {
                    Toast.makeText(this@MainActivity, "MQTT Connection Failed", Toast.LENGTH_SHORT).show()
                }
            })
        } catch (e: Exception) {
            e.printStackTrace()
        }
    }

    private fun publishMqtt(db: Double) {
        if (mqttClient?.isConnected == true) {
            val topic = binding.etTopic.text.toString()
            val message = MqttMessage(db.toString().toByteArray())
            mqttClient?.publish(topic, message)
        }
    }
}
