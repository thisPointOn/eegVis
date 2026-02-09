# Output

I'll complete the implementation with all required components:

```filename: index.html
<!DOCTYPE html>
<html lang="en">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>EEG Feedback System - Session Mode</title>
    <link rel="stylesheet" href="styles.css">
</head>
<body>
    <div class="app-container">
        <!-- Header -->
        <header class="app-header">
            <h1>EEG Session Mode</h1>
            <p class="subtitle">Understanding your mental states through mindful awareness</p>
            <nav class="main-nav">
                <button class="nav-btn" onclick="showScreen('session-screen')" id="nav-session">Session</button>
                <button class="nav-btn" onclick="showScreen('history-screen')" id="nav-history">History</button>
                <button class="nav-btn" onclick="showScreen('settings-screen')" id="nav-settings">Settings</button>
            </nav>
        </header>

        <!-- Disclaimer -->
        <div class="disclaimer" id="disclaimer">
            <div class="disclaimer-content">
                <h3>Important Notice</h3>
                <p>This system is designed for personal awareness and understanding, not medical diagnosis or treatment. 
                   It helps you explore patterns in your mental states through guided reflection.</p>
                <p><strong>Remember:</strong> This is about understanding yourself, not optimizing or judging your mental states.</p>
                <button class="btn-primary" onclick="closeDisclaimer()">I Understand</button>
            </div>
        </div>

        <!-- Onboarding Screen -->
        <div class="screen" id="onboarding-screen">
            <div class="onboarding-content">
                <h2>Welcome to Your EEG Journey</h2>
                <p>Let's establish your personal baseline patterns. This 10-minute process will help you understand your unique mental state signatures.</p>
                
                <div class="baseline-steps">
                    <div class="step">
                        <span class="step-number">1</span>
                        <span class="step-text">3 minutes: Rest & Relaxation</span>
                    </div>
                    <div class="step">
                        <span class="step-number">2</span>
                        <span class="step-text">3 minutes: Focused Attention</span>
                    </div>
                    <div class="step">
                        <span class="step-number">3</span>
                        <span class="step-text">2 minutes: Eyes Closed</span>
                    </div>
                    <div class="step">
                        <span class="step-number">4</span>
                        <span class="step-text">2 minutes: Eyes Open</span>
                    </div>
                </div>

                <button class="btn-primary" onclick="startBaseline()">Begin Baseline Setup</button>
                <button class="btn-secondary" onclick="skipToSession()" id="skip-btn" style="display: none;">Skip (Use Previous Baseline)</button>
            </div>
        </div>

        <!-- Baseline Screen -->
        <div class="screen" id="baseline-screen" style="display: none;">
            <div class="baseline-content">
                <h2 id="baseline-title">Setting Up Your Baseline</h2>
                <div class="baseline-progress">
                    <div class="progress-bar">
                        <div class="progress-fill" id="baseline-progress-fill"></div>
                    </div>
                    <span class="progress-text" id="baseline-progress-text">Step 1 of 4</span>
                </div>
                
                <div class="baseline-instruction">
                    <h3 id="baseline-instruction-title">Rest & Relaxation</h3>
                    <p id="baseline-instruction-text">Find a comfortable position and simply relax. Let your mind wander naturally.</p>
                    <div class="timer" id="baseline-timer">3:00