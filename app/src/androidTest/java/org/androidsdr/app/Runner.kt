package org.androidsdr.app

import android.app.Application
import androidx.test.runner.AndroidJUnitRunner

/** The tests are not the user: they pass by the legal notice without accepting it for them. */
class Runner : AndroidJUnitRunner() {
    override fun callApplicationOnCreate(app: Application) {
        Legal.testing = true
        super.callApplicationOnCreate(app)
    }
}
