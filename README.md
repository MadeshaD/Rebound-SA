<img width="1920" alt="Rebound Logo" src="https://github.com/user-attachments/assets/fb992ec4-18e6-43e6-9dfd-33ee1a4c5703" />

# Rebound - spatial audio for GTA San Andreas

**Rebound** is a plugin that adds dynamic echoes, reverberation, and spatial audio processing to the game using the Steam Audio library. Sound can change depending on the positions of its sources and the surrounding geometry.

## Main features
- **Dynamic echoes and reverberation.** Sound reflections from nearby surfaces and a gradually fading reverberation tail.
- **Source position awareness.** Reflections can be influenced by the position of a vehicle, character, or other sound source.
- **Obstacles and sound propagation.** Direct sound occlusion, transmission through materials, and routing around obstacles through available openings.
- **Spatial reflections.** First-order Ambisonics helps convey the direction of reflected sound.
- **Reworked Doppler effect.** Pitch changes based on the relative motion of the source and the listener.
- **Reworked underwater audio.** Submerging applies high-frequency filtering, adjustable attenuation, and modulation. Processing also covers the radio in submerged vehicles.
- **Low-health effect.** As CJ loses health, high frequencies fade, bass reverberation grows louder and lasts longer, and ringing in his ears intensifies.
- **Explosion concussion.** Taking damage from an explosion briefly muffles the audio and causes ringing in CJ’s ears. The strength of the effect depends on how close CJ is to the center of the blast and how much damage he takes.

## Installation and controls
Move the folder containing the files from the archive into your `modloader` folder or the game directory. By default, **F8** reloads the INI file while the game is running.

## Note
This plugin was generated entirely using AI.
