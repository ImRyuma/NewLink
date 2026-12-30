// Reads made-up packets the way NewLink's driver writes them (StreamServer::SendFace); run by build.ps1 -Test.
using System;
using VRCFaceTracking.Core.Params.Data;
using VRCFaceTracking.Core.Params.Expressions;

namespace NewLinkVRCFT
{
    internal static class NewLinkModuleTest
    {
        private static FaceExtras Read(uint source, uint flags)
        {
            var packet = new byte[896];
            BitConverter.GetBytes(FaceExtras.Magic).CopyTo(packet, FaceExtras.Offset);
            BitConverter.GetBytes(source).CopyTo(packet, FaceExtras.Offset + 4);
            BitConverter.GetBytes(flags).CopyTo(packet, FaceExtras.Offset + 8);
            return FaceReceiver.ReadExtras(packet, 0);
        }

        private static int Main()
        {
            int failed = 0;
            void Check(bool ok, string what) { if (!ok) { failed++; Console.WriteLine("FAIL " + what); } }
            const uint valid = 1u, both = FaceExtras.FlagHasFace | FaceExtras.FlagHasEyes;

            var e = Read(FaceExtras.SourceHtc, valid | both | FaceExtras.FlagEyeWeights);
            Check(e.Source == FaceExtras.SourceHtc && e.HasEyes && e.HasFace, "HTC packet recognised");
            Check(e.EyeWeightsValid && !e.LipWeightsValid, "HTC eye tracker alone");
            e = Read(FaceExtras.SourceHtc, valid | both | FaceExtras.FlagLipWeights);
            Check(!e.EyeWeightsValid && e.LipWeightsValid, "HTC lip tracker alone");
            e = Read(FaceExtras.SourceMeta, valid | FaceExtras.FlagHasEyes | FaceExtras.FlagEyeDir);
            Check(e.EyeDirValid && e.HasEyes && !e.HasFace, "Meta eyes only");
            e = FaceReceiver.ReadExtras(new byte[896], 0);
            Check(e.Source == FaceExtras.SourcePico && e.HasEyes && e.HasFace, "PICO packet without NewLink's fields");

            var eye = new UnifiedEyeData();
            Mapping.NeutralPupils(eye);
            for (int i = 0; i < 2; i++) Check(Math.Abs(eye.Combined().PupilDiameter_MM - 0.5f) < 1e-3f, "pupils half dilated");
            var weights = new float[P.Count];
            weights[M.TongueOut] = 0.8f;
            var shapes = new UnifiedExpressionShape[(int)UnifiedExpressions.Max + 1];
            MetaMapping.FaceShapes(weights, shapes);
            Check(shapes[(int)UnifiedExpressions.TongueOut].Weight == 0.8f, "Meta tongue out");

            // Meta: an eye lost keeps the last gaze; the look weights count only when they are valid.
            eye.Left.Gaze.x = 0.3f;
            MetaMapping.Eyes(new float[P.Count], new FaceExtras(), eye);
            Check(eye.Left.Gaze.x == 0.3f, "Meta eyes lost: the last gaze stays");
            MetaMapping.Eyes(new float[P.Count], new FaceExtras { EyeWeightsValid = true }, eye);
            Check(eye.Left.Gaze.x == 0f, "Meta look weights used when valid");

            // PICO: straight ahead reads about 0.09 up on each eye; 20 degrees down.
            float Pitch(float up, float down)
            {
                var p = new float[P.Count];
                p[P.EyeLookUp_L] = p[P.EyeLookUp_R] = up;
                p[P.EyeLookDown_L] = p[P.EyeLookDown_R] = down;
                Mapping.Eyes(p, eye);
                return MathF.Atan(eye.Combined().Gaze.y) * 180f / MathF.PI;
            }
            Check(Math.Abs(Pitch(0.09f, 0f)) < 1f, "PICO straight ahead");
            Check(Math.Abs(Pitch(0f, 0.358f) + 20f) < 0.5f, "PICO 20 degrees down");

            // HTC: each tongue and jaw weight where VRCFaceTracking expects it.
            float Htc(UnifiedExpressions shape, params (int Index, float Value)[] set)
            {
                var h = new float[P.Count];
                foreach (var (index, value) in set) h[index] = value;
                var s = new UnifiedExpressionShape[(int)UnifiedExpressions.Max + 1];
                HtcMapping.EyeShapes(h, s);
                HtcMapping.FaceShapes(h, s);
                return s[(int)shape].Weight;
            }
            Check(Math.Abs(Htc(UnifiedExpressions.JawOpen, (H.MouthApeShape, 0.6f), (H.JawOpen, 0.1f)) - 0.7f) < 1e-3f, "HTC jaw open behind closed lips");
            Check(Htc(UnifiedExpressions.TongueOut, (H.TongueLongStep1, 1f)) == 0.5f, "HTC tongue just past the teeth");
            Check(Htc(UnifiedExpressions.TongueLeft, (14 + 27, 1f)) == 1f && Htc(UnifiedExpressions.TongueRight, (14 + 28, 1f)) == 1f &&
                  Htc(UnifiedExpressions.TongueUp, (14 + 29, 1f)) == 1f && Htc(UnifiedExpressions.TongueDown, (14 + 30, 1f)) == 1f &&
                  Htc(UnifiedExpressions.TongueRoll, (14 + 31, 1f)) == 1f, "HTC tongue directions");
            Check(Htc(UnifiedExpressions.MouthUpperUpLeft, (H.MouthUpperUpLeft, 0.8f), (H.MouthUpperOverturn, 0.8f)) == 0f, "HTC lips in an O");
            Check(Htc(UnifiedExpressions.BrowInnerUpLeft, (H.LeftWide, 1f)) == 1f && Htc(UnifiedExpressions.BrowLowererRight, (H.RightSqueeze, 1f)) == 1f,
                "HTC brows follow the eyes");

            // At rest: the eyes and brows on one side, the rest of the face on the other.
            for (int i = 0; i < shapes.Length; i++) shapes[i].Weight = 1f;
            Mapping.NeutralEyes(eye, shapes);
            Check(eye.Left.Openness == 1f && eye.Right.Gaze.y == 0f, "eyes at rest");
            Check(shapes[(int)UnifiedExpressions.EyeSquintLeft].Weight == 0f && shapes[(int)UnifiedExpressions.BrowOuterUpLeft].Weight == 0f &&
                  shapes[(int)UnifiedExpressions.CheekPuffLeft].Weight == 1f && shapes[(int)UnifiedExpressions.JawOpen].Weight == 1f, "only the eyes at rest");
            Mapping.NeutralFace(shapes);
            Check(shapes[(int)UnifiedExpressions.JawOpen].Weight == 0f && shapes[(int)UnifiedExpressions.TongueOut].Weight == 0f, "face at rest");

            Console.WriteLine(failed == 0 ? "module test: all passed" : "module test: " + failed + " failed");
            return failed;
        }
    }
}
