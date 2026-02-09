import dgram from "dgram";
import { Neurosity } from "@neurosity/sdk";

const {
  NEUROSITY_DEVICE_ID: DEVICE_ID,
  NEUROSITY_EMAIL: EMAIL,
  NEUROSITY_PASSWORD: PASSWORD,
  EEG_UDP_PORT: UDP_PORT = "9001",
  EEG_UDP_HOST: UDP_HOST = "127.0.0.1",
} = process.env;

if (!DEVICE_ID || !EMAIL || !PASSWORD) {
  console.error(
    "Missing Neurosity credentials. Set NEUROSITY_DEVICE_ID, NEUROSITY_EMAIL, NEUROSITY_PASSWORD."
  );
  process.exit(1);
}

const socket = dgram.createSocket("udp4");
const neurosity = new Neurosity({ deviceId: DEVICE_ID });

async function main() {
  await neurosity.login({ email: EMAIL, password: PASSWORD });
  console.log(
    `Logged in to Neurosity. Streaming raw brainwaves to udp://${UDP_HOST}:${UDP_PORT}`
  );

  // Crown raw emits epochs of 16 samples (~62.5 ms) across channels.
  const sub = neurosity.brainwaves("raw").subscribe({
    next: (epoch) => {
      try {
        const payload = Buffer.from(JSON.stringify(epoch));
        socket.send(payload, Number(UDP_PORT), UDP_HOST);
      } catch (err) {
        console.error("Failed to forward epoch", err);
      }
    },
    error: (err) => {
      console.error("Neurosity subscription error", err);
    },
  });

  process.on("SIGINT", async () => {
    console.log("\nShutting down...");
    sub.unsubscribe();
    socket.close();
    await neurosity.logout();
    process.exit(0);
  });
}

main().catch((err) => {
  console.error("Fatal error starting ingest", err);
  process.exit(1);
});
