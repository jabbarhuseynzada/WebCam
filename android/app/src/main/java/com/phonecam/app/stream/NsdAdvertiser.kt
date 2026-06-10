package com.phonecam.app.stream

import android.content.Context
import android.net.nsd.NsdManager
import android.net.nsd.NsdServiceInfo
import android.os.Build
import android.util.Log

/** Advertises the running server via mDNS/DNS-SD so the desktop can auto-discover it. */
class NsdAdvertiser(context: Context) {
    private companion object { const val TAG = "NsdAdvertiser" }

    private val nsdManager = context.getSystemService(Context.NSD_SERVICE) as NsdManager
    private var registrationListener: NsdManager.RegistrationListener? = null

    fun register(port: Int) {
        if (registrationListener != null) return
        val info = NsdServiceInfo().apply {
            serviceName = "PhoneCam ${Build.MODEL}"
            serviceType = Protocol.SERVICE_TYPE
            setPort(port)
        }
        val listener = object : NsdManager.RegistrationListener {
            override fun onServiceRegistered(i: NsdServiceInfo) {
                Log.i(TAG, "registered ${i.serviceName}")
            }
            override fun onRegistrationFailed(i: NsdServiceInfo, error: Int) {
                Log.w(TAG, "registration failed: $error")
            }
            override fun onServiceUnregistered(i: NsdServiceInfo) {}
            override fun onUnregistrationFailed(i: NsdServiceInfo, error: Int) {}
        }
        registrationListener = listener
        nsdManager.registerService(info, NsdManager.PROTOCOL_DNS_SD, listener)
    }

    fun unregister() {
        registrationListener?.let { runCatching { nsdManager.unregisterService(it) } }
        registrationListener = null
    }
}
